// SPDX-License-Identifier: GPL-2.0-only
#include <linux/firmware.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/string.h>
#include <linux/unaligned.h>

#include "pef32001.h"

static char *bbd_name = "DXS_BBD_IBB12.bin";
module_param(bbd_name, charp, 0444);
MODULE_PARM_DESC(bbd_name, "BBD firmware file name (empty to skip)");

static int pef_bbd_find(const u8 *bbd, size_t size, u16 tag, u16 index,
			const u8 **data, size_t *len)
{
	size_t i = 0;
	u16 found = 0;

	while (i + 8 <= size) {
		u16 t = get_unaligned_be16(bbd + i);
		u32 l = get_unaligned_be32(bbd + i + 4);

		if (t == BBD_TAG_END)
			break;
		if (i + 8 + l > size)
			return -EINVAL;
		if (t == tag) {
			if (found == index) {
				*data = bbd + i + 8;
				*len = l;
				return 0;
			}
			found++;
		}
		i += 8 + l;
	}

	return -ENOENT;
}

static int pef_bbd_cram(struct slic_chip *slic, u8 dest, const u8 *data,
			size_t len)
{
	size_t pos = 0, words;
	u16 offset;
	u32 hdr;

	if (len < 4 || ((len - 4) & 1))
		return -EINVAL;

	offset = get_unaligned_be16(data);
	words = (len - 4) / 2;

	while (words) {
		u8 cmdbuf[PEF_MBX_MAX_BYTES];
		size_t msg_len, nwords;
		u16 block_offset;

		msg_len = (words + 1) * 2;
		if (msg_len > DXS_SDD_COEFF_MAXLEN)
			msg_len = DXS_SDD_COEFF_MAXLEN;
		msg_len &= ~3u;
		if (msg_len < 4)
			return -EINVAL;
		nwords = msg_len / 2 - 1;

		block_offset = offset + pos;
		hdr = DXS_HDR(DXS_CMD_SDD, DXS_MOD_SDD, DXS_CHAN_A,
			      DXS_SDD_COEFF_ECMD, msg_len);
		put_unaligned_be32(hdr, cmdbuf);
		cmdbuf[4] = ((dest & 1) << 7) | (block_offset >> 3);
		cmdbuf[5] = ((block_offset & 7) << 5) | nwords;
		memcpy(cmdbuf + 6, data + 2 + pos * 2, nwords * 2);

		if (pef_mbx_write_bytes(slic, cmdbuf, 4 + msg_len))
			return -EIO;

		pos += nwords;
		words -= nwords;
	}

	return 0;
}

static int pef_bbd_ring(struct slic_chip *slic, const u8 *p)
{
	u32 hdr = DXS_HDR(DXS_CMD_SDD, DXS_MOD_SDD, DXS_CHAN_A,
			  DXS_SDD_RING_CFG_ECMD, DXS_SDD_RING_CFG_LEN);
	u32 w[5];

	w[0] = get_unaligned_be16(p + 2) |
	       ((u32)(p[0] & 0x07) << 24) |
	       ((u32)((p[0] >> 3) & 1) << 27) |
	       ((u32)((p[0] >> 4) & 3) << 28);
	w[1] = get_unaligned_be16(p + 6) |
	       ((u32)get_unaligned_be16(p + 4) << 16);
	w[2] = get_unaligned_be16(p + 0x0a) |
	       ((u32)get_unaligned_be16(p + 8) << 16);
	w[3] = get_unaligned_be16(p + 0x0e) |
	       ((u32)get_unaligned_be16(p + 0x0c) << 16);
	w[4] = get_unaligned_be16(p + 0x12);

	return pef_cmd_write(slic, hdr, w, ARRAY_SIZE(w));
}

static int pef_bbd_basic(struct slic_chip *slic, const u8 *p)
{
	u32 hdr = DXS_HDR(DXS_CMD_SDD, DXS_MOD_SDD, DXS_CHAN_A,
			  DXS_SDD_BASIC_CFG_ECMD, DXS_SDD_BASIC_CFG_LEN);
	u32 w[5];

	w[0] = ((u32)((p[3] & 0x20) >> 5) << 5) |
	       ((u32)(p[2] & 0x0f) << 8) |
	       ((u32)((p[2] & 0xf0) >> 4) << 12) |
	       ((u32)((p[1] & 0xf0) >> 4) << 20) |
	       ((u32)(p[0] & 0x0f) << 24);
	w[1] = get_unaligned_be16(p + 6) |
	       ((u32)((p[5] & 0x06) >> 1) << 17) |
	       ((u32)((p[5] & 0xf1) >> 3) << 19) |
	       ((u32)(p[4] & 0x0f) << 24) |
	       ((u32)((p[4] & 0xf0) >> 4) << 28);
	w[2] = get_unaligned_be16(p + 0x0a) |
	       ((u32)get_unaligned_be16(p + 8) << 16);
	w[3] = (u32)get_unaligned_be16(p + 0x0c) << 16;
	w[4] = get_unaligned_be16(p + 0x12) |
	       ((u32)get_unaligned_be16(p + 0x10) << 16);

	return pef_cmd_write(slic, hdr, w, ARRAY_SIZE(w));
}

static int pef_bbd_dcdc(struct slic_chip *slic, const u8 *p)
{
	u32 hdr = DXS_HDR(DXS_CMD_SDD, DXS_MOD_SDD, DXS_CHAN_A,
			  DXS_SDD_DCDC_CFG_ECMD, DXS_SDD_DCDC_CFG_LEN);
	u32 resp[3] = { 0 };
	u32 w[2];
	int ret;

	/*
	 * OEM dxs_bbd_BlockHandler(), tag 0x1009:
	 *   bits  0-15  p[2]:p[3]
	 *   bits 16-18  p[1] bits 0-2
	 *   bit  19     preserved from the current DC/DC configuration
	 *   bits 20-23  p[1] bits 4-7 (DC/DC type index)
	 *   bits 24-27  p[0] bits 0-3
	 *   bits 28-31  p[0] bits 4-7
	 */
	w[0] = (u32)get_unaligned_be16(p + 2) |
	       ((u32)(p[1] & 0x07) << 16) |
	       ((u32)((p[1] >> 4) & 0x0f) << 20) |
	       ((u32)(p[0] & 0x0f) << 24) |
	       ((u32)((p[0] >> 4) & 0x0f) << 28);
	w[1] = (u32)p[7] | ((u32)p[6] << 8) |
	       ((u32)p[5] << 16) | ((u32)p[4] << 24);

	ret = pef_cmd_read(slic, hdr, resp, ARRAY_SIZE(resp));
	if (!ret)
		w[0] |= resp[1] & 0x00080000;

	return pef_cmd_write(slic, hdr, w, ARRAY_SIZE(w));
}

static int pef_bbd_apply(struct slic_chip *slic, const u8 *bbd, size_t size)
{
	const u8 *data;
	size_t len;
	int ret;

	ret = pef_bbd_find(bbd, size, BBD_TAG_CRAM, 0, &data, &len);
	if (!ret)
		ret = pef_bbd_cram(slic, 0, data, len);
	if (ret)
		dev_warn(slic->dev, "PEF32001 CRAM BBD failed: %d\n", ret);

	ret = pef_bbd_find(bbd, size, BBD_TAG_CRAM2, 0, &data, &len);
	if (!ret)
		ret = pef_bbd_cram(slic, 1, data, len);
	if (ret)
		dev_warn(slic->dev, "PEF32001 CRAM2 BBD failed: %d\n", ret);

	ret = pef_bbd_find(bbd, size, BBD_TAG_RING, 0, &data, &len);
	if (!ret && len >= DXS_SDD_RING_CFG_LEN)
		ret = pef_bbd_ring(slic, data);
	if (ret)
		dev_warn(slic->dev, "PEF32001 ring BBD failed: %d\n", ret);

	ret = pef_bbd_find(bbd, size, BBD_TAG_BASIC, 0, &data, &len);
	if (!ret && len >= DXS_SDD_BASIC_CFG_LEN)
		ret = pef_bbd_basic(slic, data);
	if (ret)
		dev_warn(slic->dev, "PEF32001 basic BBD failed: %d\n", ret);

	ret = pef_bbd_find(bbd, size, BBD_TAG_DCDC, 0, &data, &len);
	if (!ret && len >= DXS_SDD_DCDC_CFG_LEN)
		ret = pef_bbd_dcdc(slic, data);
	if (ret)
		dev_warn(slic->dev, "PEF32001 DC/DC BBD failed: %d\n", ret);

	return 0;
}

int pef_bbd_load(struct slic_chip *slic)
{
	const struct firmware *fw;
	int ret;

	if (!bbd_name || !*bbd_name)
		return 0;

	ret = request_firmware(&fw, bbd_name, slic->dev);
	if (ret) {
		dev_warn(slic->dev, "PEF32001 BBD %s unavailable: %d\n",
			 bbd_name, ret);
		return 0;
	}

	ret = pef_bbd_apply(slic, fw->data, fw->size);
	release_firmware(fw);
	return ret;
}

