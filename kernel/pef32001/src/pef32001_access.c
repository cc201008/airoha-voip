// SPDX-License-Identifier: GPL-2.0-only
#include <linux/delay.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/string.h>
#include <linux/unaligned.h>

#include "pef32001.h"

static int pef_reg_read16(struct slic_chip *slic, u8 reg, u16 *val)
{
	u8 buf[2];
	int ret;

	ret = slic_transport_read(slic->transport, reg, buf, sizeof(buf));
	if (ret)
		return ret;
	*val = get_unaligned_be16(buf);
	return 0;
}

static int pef_reg_write16(struct slic_chip *slic, u8 reg, u16 val)
{
	u8 buf[2];

	put_unaligned_be16(val, buf);
	return slic_transport_write(slic->transport, reg, buf, sizeof(buf));
}

/*
 * OEM DXS_ResetController(): send the two controller reset commands,
 * configure the host interface with HOST_CFG=0x0084, wait for the DXS
 * boot-info handshake and then program the default interrupt enables.
 *
 * HOST_CFG=0x0006 is only used by the early SPI detection path; it
 * disables the command mailbox and makes every later DXS command time
 * out with HOST_LEN=0xffff.
 */
int pef_dxs_spi_setup(struct slic_chip *slic)
{
	u32 zero = 0;
	unsigned int i;
	u16 val = 0;
	int ret;

	ret = pef_cmd_write(slic, DXS_HDR(0x01, 0, 0, 0x07, 4), &zero, 1);
	if (ret)
		return ret;
	ret = pef_cmd_write(slic, DXS_HDR(0x01, 0, 1, 0x07, 4), &zero, 1);
	if (ret)
		return ret;

	msleep(100);

	ret = pef_reg_write16(slic, DXS_HOST_BCFG, 0);
	if (ret)
		return ret;
	ret = pef_reg_write16(slic, DXS_HOST_CFG, 0x0084);
	if (ret)
		return ret;

	for (i = 0; i < 500; i++) {
		ret = pef_reg_read16(slic, DXS_HOST_BINF, &val);
		if (ret)
			return ret;
		if (val & 0xf0)
			break;
		msleep(2);
	}
	if (i == 500) {
		dev_err(slic->dev, "PEF32001 BINF timeout (last %04x)\n", val);
		return -ETIMEDOUT;
	}

	ret = pef_reg_write16(slic, DXS_HOST_IEN1, 0x0801);
	if (ret)
		return ret;
	ret = pef_reg_write16(slic, DXS_HOST_IEN2, 0x0300);
	if (ret)
		return ret;

	dev_info(slic->dev, "PEF32001 host ready (BINF=%04x)\n", val);
	msleep(10);
	return 0;
}

static int pef_mbx_wait_space(struct slic_chip *slic, size_t bytes)
{
	unsigned int i;
	u16 len;
	int ret;

	for (i = 0; i < 100; i++) {
		ret = pef_reg_read16(slic, DXS_HOST_LEN, &len);
		if (ret)
			return ret;
		if (((len & 0x7f) << 1) >= bytes)
			return 0;
		usleep_range(1000, 2000);
	}

	return -ETIMEDOUT;
}

int pef_mbx_write_bytes(struct slic_chip *slic, const u8 *buf,
			       size_t len)
{
	int ret;

	if (!len || (len & 3) || len > PEF_MBX_MAX_BYTES)
		return -EINVAL;

	ret = pef_mbx_wait_space(slic, len);
	if (ret)
		return ret;

	return slic_transport_write(slic->transport, DXS_HOST_DATA, buf, len);
}

int pef_mbx_read(struct slic_chip *slic, u32 *words,
			size_t max_words, size_t *nwords)
{
	u8 buf[PEF_MBX_MAX_BYTES];
	size_t i, n16;
	u16 len;
	int ret;

	ret = pef_reg_read16(slic, DXS_HOST_LEN, &len);
	if (ret)
		return ret;

	n16 = len >> 8;
	if (!n16)
		return -EAGAIN;
	if ((n16 & 1) || (n16 * 2 > sizeof(buf)))
		return -EIO;
	if (n16 / 2 > max_words)
		n16 = max_words * 2;

	ret = slic_transport_read(slic->transport, DXS_HOST_DATA, buf,
				  n16 * 2);
	if (ret)
		return ret;

	for (i = 0; i < n16 / 2; i++)
		words[i] = get_unaligned_be32(buf + i * 4);
	*nwords = n16 / 2;
	return 0;
}

bool pef_is_event(u32 hdr)
{
	return ((hdr >> 24) & 0x1f) == 9 &&
	       ((hdr >> 13) & 0x7) == 1 &&
	       ((hdr >> 8) & 0x1f) == 4;
}

int pef_opmode_set(struct slic_chip *slic, u8 opmode);

bool pef_scan_outbox(struct slic_chip *slic, const u32 *msg,
			    size_t nwords, u32 match,
			    u32 *resp, size_t resp_words)
{
	size_t i = 0;

	while (i < nwords) {
		u32 hdr = msg[i];
		size_t words = ((hdr & 0xff) + 4) / 4;

		if (!words || words > nwords - i) {
			dev_dbg(slic->dev, "PEF32001 short outbox at %zu/%zu\n",
				i, nwords);
			break;
		}

		if (pef_is_event(hdr)) {
			pef_handle_event(slic, &msg[i], words);
		} else if (match &&
			   (hdr & 0x7fffffff) == (match & 0x7fffffff)) {
			if (resp) {
				size_t copy = min(words, resp_words);

				memcpy(resp, &msg[i], copy * 4);
			}
			return true;
		} else {
			dev_dbg(slic->dev, "PEF32001 unexpected outbox %08x\n",
				hdr);
		}

		i += words;
	}

	return false;
}

int pef_cmd_read(struct slic_chip *slic, u32 hdr,
			u32 *resp, size_t resp_words)
{
	u8 buf[4];
	u32 msg[PEF_MBX_MAX_BYTES / 4];
	size_t i, nwords;
	int ret;

	put_unaligned_be32(hdr | BIT(31), buf);
	ret = pef_mbx_write_bytes(slic, buf, sizeof(buf));
	if (ret)
		return ret;

	for (i = 0; i < PEF_CMD_TIMEOUT_MS; i++) {
		ret = pef_mbx_read(slic, msg, ARRAY_SIZE(msg), &nwords);
		if (ret == -EAGAIN) {
			msleep(1);
			continue;
		}
		if (ret)
			return ret;
		if (!nwords) {
			msleep(1);
			continue;
		}
		if (pef_scan_outbox(slic, msg, nwords, hdr,
				    resp, resp_words))
			return 0;
		msleep(1);
	}

	{
		u16 len = 0;

		pef_reg_read16(slic, DXS_HOST_LEN, &len);
		dev_err(slic->dev, "PEF32001 cmd %08x timeout (LEN=%04x)\n",
			hdr, len);
	}

	return -ETIMEDOUT;
}

int pef_cmd_write(struct slic_chip *slic, u32 hdr,
			 const u32 *payload, size_t payload_words)
{
	u8 buf[PEF_MBX_MAX_BYTES];
	size_t i;

	if (4 + payload_words * 4 > sizeof(buf))
		return -EINVAL;

	put_unaligned_be32(hdr, buf);
	for (i = 0; i < payload_words; i++)
		put_unaligned_be32(payload[i], buf + 4 + i * 4);

	return pef_mbx_write_bytes(slic, buf, 4 + payload_words * 4);
}

int pef_opmode_set(struct slic_chip *slic, u8 opmode)
{
	u32 hdr = DXS_HDR(DXS_CMD_SDD, DXS_MOD_SDD, DXS_CHAN_A,
			  DXS_SDD_OPMODE_ECMD, DXS_SDD_OPMODE_LEN);
	u32 payload = (u32)opmode << 16;

	return pef_cmd_write(slic, hdr, &payload, 1);
}

int pef_read_fw_version(struct slic_chip *slic)
{
	u32 hdr = DXS_HDR(DXS_CMD_EOP, DXS_MOD_SYS, DXS_CHAN_A,
			  DXS_FW_SYS_VERS_ECMD, DXS_FW_SYS_VERS_LEN);
	u32 resp[3] = { 0, 0, 0 };
	u8 dev, maj, min, hf;
	int ret;

	ret = pef_cmd_read(slic, hdr, resp, ARRAY_SIZE(resp));
	if (ret)
		return ret;

	dev = (resp[1] >> 24) & 0xff;
	maj = resp[2] & 0xff;
	min = (resp[2] >> 8) & 0xff;
	hf = (resp[2] >> 16) & 0xff;
	if (!dev || dev == 0xff) {
		dev_warn(slic->dev, "PEF32001 invalid device id %02x; continuing\n",
			 dev);
		slic->rcn = 0x0c;
		slic->pcn = 0;
		return 0;
	}

	slic->rcn = dev;
	slic->pcn = 0;
	dev_info(slic->dev, "PEF32001 chip %02x fw %u.%u.%u\n",
		 dev, maj, min, hf);
	if (dev != 0x0c)
		dev_warn(slic->dev, "PEF32001: expected chip 0x0c, got 0x%02x\n",
			 dev);

	return 0;
}

