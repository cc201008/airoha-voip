// SPDX-License-Identifier: GPL-2.0-only
#include <linux/delay.h>
#include <linux/irqflags.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/string.h>
#include <linux/unaligned.h>

#include "pef32001.h"

extern const u8 duslicxs_fw[];
extern const size_t duslicxs_fw_len;

static int fw_image = -1;
module_param(fw_image, int, 0644);
MODULE_PARM_DESC(fw_image, "Force DUSLIC-XS image 0/1/2 (default: read version)");

static int download = 1;
module_param(download, int, 0644);
MODULE_PARM_DESC(download, "Download DUSLIC-XS firmware (0 keeps the running app)");

static int pef_wait_binf(struct slic_chip *slic, unsigned int tries)
{
	u16 val = 0;
	int ret;

	while (tries--) {
		ret = pef_reg_read16(slic, DXS_HOST_BINF, &val);
		if (ret)
			return ret;
		if ((val & 0xf0) && val != 0xffff)
			return 0;
		msleep(2);
	}

	return -ETIMEDOUT;
}

/*
 * OEM DXS_ResetController().  Mode 2 selects BCFG=3 and is used before a
 * firmware download; HOST_CFG is 0x84 for the CSI interface.
 */
static int pef_dxs_reset(struct slic_chip *slic, u8 mode)
{
	int ret;

	ret = pef_reg_write16(slic, DXS_HOST_BCFG, mode == 2 ? 3 : 0);
	if (ret)
		return ret;
	ret = pef_reg_write16(slic, DXS_HOST_CFG, 0x0084);
	if (ret)
		return ret;

	if (mode == 0)
		return pef_wait_binf(slic, 500);

	return 0;
}

static int pef_read_version_raw(struct slic_chip *slic, u8 *ver)
{
	u32 hdr = DXS_HDR(DXS_CMD_EOP, DXS_MOD_SYS, DXS_CHAN_A,
			  DXS_FW_SYS_VERS_ECMD, DXS_FW_SYS_VERS_LEN);
	u32 resp[4] = { 0, 0, 0, 0 };
	int ret;

	ret = pef_cmd_read(slic, hdr, resp, ARRAY_SIZE(resp));
	if (ret)
		return ret;

	/* Response dwords are stored natively, like the vendor buffer. */
	memcpy(ver, resp, sizeof(resp));
	dev_info(slic->dev, "PEF32001 version raw: %*ph\n", 16, ver);
	return 0;
}

static int pef_fw_image(const u8 *fw, size_t fw_len, int img,
			u32 *off, u32 *len)
{
	u32 hdr[11];
	u32 rel, sz;
	int i;

	if (fw_len < 0x2c)
		return -EINVAL;

	for (i = 0; i < ARRAY_SIZE(hdr); i++)
		hdr[i] = get_unaligned_be32(fw + i * 4);
	if (hdr[0] != 0xd0000001 || hdr[2] != 0x44585346)
		return -EINVAL;

	switch (img) {
	case 0:
		rel = hdr[5];
		sz = hdr[6];
		break;
	case 1:
		rel = hdr[7];
		sz = hdr[8];
		break;
	case 2:
		rel = hdr[9];
		sz = hdr[10];
		break;
	default:
		return -EINVAL;
	}

	if (!sz || 0x2c + rel + sz > fw_len)
		return -EINVAL;

	*off = 0x2c + rel;
	*len = sz;
	return 0;
}

int pef_fw_init(struct slic_chip *slic)
{
	u32 caps[2] = { 0 };
	int ret, caps_ret;

	/*
	 * OEM DXS_TAPI_LL_FW_Init: version read, then the caps command
	 * 0x0600E704 (header length byte 4), then dxs_DefaultRegInit().
	 */
	caps_ret = pef_cmd_read(slic, 0x0600e704, caps, ARRAY_SIZE(caps));
	if (caps_ret)
		dev_warn(slic->dev,
			 "PEF32001 FW caps read failed: %d\n", caps_ret);

	ret = pef_reg_write16(slic, DXS_HOST_IEN1, 0x0801);
	if (ret)
		return ret;
	ret = pef_reg_write16(slic, DXS_HOST_IEN2, 0x0300);
	if (ret)
		return ret;

	return caps_ret;
}

int pef_fw_download(struct slic_chip *slic)
{
	const u8 *fw = duslicxs_fw;
	size_t fw_len = duslicxs_fw_len;
	u8 ver[16] = { 0 };
	size_t i;
	u32 off, len;
	unsigned long flags;
	int img, ret;

	if (fw_len < 0x2c)
		return -EINVAL;

	if (!download) {
		/* Keep the running application; leave the CSI mailbox mode. */
		ret = pef_reg_write16(slic, DXS_HOST_CFG, 0x0006);
		if (ret)
			return ret;
		msleep(10);
		dev_info(slic->dev, "PEF32001 firmware download skipped\n");
		return 0;
	}

	if (fw_image >= 0) {
		img = fw_image;
	} else {
		/* The bootloader must be up before the version query. */
		ret = pef_wait_binf(slic, 10);
		if (ret)
			return ret;

		ret = pef_read_version_raw(slic, ver);
		if (ret)
			return ret;

		/*
		 * Byte 11 of the bootloader version selects the layout;
		 * byte 5 bit 0 selects between the second and third image.
		 */
		switch (ver[11] & 0x7f) {
		case 1:
			img = 0;
			break;
		case 2:
			img = (ver[5] & 1) ? 1 : 2;
			break;
		default:
			dev_warn(slic->dev,
				 "PEF32001 unknown firmware version %02x\n",
				 ver[11] & 0x7f);
			return -EINVAL;
		}
	}

	ret = pef_fw_image(fw, fw_len, img, &off, &len);
	if (ret)
		return ret;

	ret = pef_dxs_reset(slic, 2);
	if (ret)
		return ret;
	msleep(200);

	/*
	 * OEM DXS_DwldPatch() disables interrupts for the whole patch
	 * download so the bootloader sees a continuous byte stream.
	 */
	local_irq_save(flags);
	for (i = 0; i + 4 <= len; i += 4) {
		ret = slic_transport_write(slic->transport, DXS_HOST_DATA,
					   fw + off + i, 4);
		if (ret)
			break;
	}
	local_irq_restore(flags);

	if (ret)
		return ret;

	ret = pef_wait_binf(slic, 500);
	if (ret) {
		dev_err(slic->dev, "PEF32001 image %d did not boot (%d)\n",
			img, ret);
		return ret;
	}

	ret = pef_reg_write16(slic, DXS_HOST_BCFG, 0);
	if (ret)
		return ret;

	/* OEM DXS_FW_Start() waits 500 ms before the post-download version. */
	msleep(1000);

	dev_info(slic->dev, "PEF32001 firmware image %d downloaded\n", img);
	return 0;
}
