// SPDX-License-Identifier: GPL-2.0-only
/*
 * Lantiq/MaxLinear PEF32001 backend for an7581-slic.
 *
 * The PEF32001 is wired to the AN7581 PCM-SPI wrapper on chip select 1.
 * Control transfers use the wrapper at 0x1fbd1000, exactly like the ZSI
 * path used by the HG5582A; the difference is the DXS command protocol
 * carried in the wrapper (two header bytes followed by big-endian data).
 *
 * The implementation here is deliberately self contained: it does not use
 * the vendor TAPI/IFXOS stack.  It provides the DXS register/mailbox access,
 * the BBD download needed for the IBB12 line interface, the PCM interface
 * setup for slot 4 and hook event handling.  Ringing is left disabled until
 * the line interface has been validated on hardware.
 */

#include <linux/delay.h>
#include <linux/firmware.h>
#include <linux/gpio/consumer.h>
#include <linux/io.h>
#include <linux/mfd/syscon.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/regmap.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/unaligned.h>
#include <linux/workqueue.h>

#include "an7581_pcm.h"
#include "an7581_slic.h"

/* PCM-SPI / CSI wrapper (same layout as the ZSI wrapper). */
#define PEF_CSI_CFG		0x00
#define PEF_CSI_TXRX		0x04
#define PEF_CSI_CTL		0x08
#define PEF_CSI_RX		0x0c
#define PEF_CSI_EN		0x10

#define PEF_CSI_CTL_READ	BIT(0)
#define PEF_CSI_CTL_TX_ACK	BIT(1)
#define PEF_CSI_CTL_RX_RDY	BIT(2)

#define PEF_CSI_CFG_MASK	0xe0ffffefu
#define PEF_CSI_CFG_VAL	0x0f000010u
#define PEF_CSI_EN_VAL		0x19

/* NP SCU (scuclk) and chip SCU registers. */
#define PEF_NP_SCU_IFACE_MODE	0x094
#define PEF_NP_SCU_RESET	0x834
#define PEF_NP_SCU_RESET_CSI	BIT(4)
#define PEF_NP_SCU_RESET_ZSI	BIT(0)
#define PEF_NP_SCU_RESET_PCM	BIT(17)

#define PEF_CHIP_SCU_CLKSRC	0x218
#define PEF_CHIP_SCU_CLKSRC_MASK	0x002f3300u
#define PEF_CHIP_SCU_CLKSRC_VAL	0x00001000u
#define PEF_CHIP_SCU_PINMUX	0x1d0
#define PEF_CHIP_SCU_PINMUX_MASK	0x00000c01u
#define PEF_CHIP_SCU_PINMUX_VAL	0x00000c01u

/* DXS host registers. */
#define DXS_HOST_CFG		0x06
#define DXS_HOST_IEN1		0x08
#define DXS_HOST_IEN2		0x0a
#define DXS_HOST_STAT1		0x0c
#define DXS_HOST_STAT2		0x0e
#define DXS_HOST_INT1		0x10
#define DXS_HOST_INT2		0x12
#define DXS_HOST_DATA		0x14
#define DXS_HOST_LEN		0x18
#define DXS_HOST_CMD		0x1c
#define DXS_HOST_BCFG		0x20
#define DXS_HOST_BINF		0x24
#define DXS_ACCESS_TEST	0x48

/* DXS SPI header bytes. */
#define DXS_SPI_HDR_READ	0xbe
#define DXS_SPI_HDR_WRITE	0x7e

/* DXS command header (little endian bitfield order). */
#define DXS_CMD_SDD		1
#define DXS_CMD_EOP		6
#define DXS_MOD_SDD		0
#define DXS_MOD_PCM		0
#define DXS_MOD_SYS		7
#define DXS_CHAN_A		0

#define DXS_HDR(cmd, mod, chan, ecmd, len) \
	((u32)(len) | ((u32)(ecmd) << 8) | ((u32)(mod) << 13) | \
	 ((u32)(chan) << 16) | ((u32)(cmd) << 24))

/* SDD commands used by the BBD. */
#define DXS_SDD_BASIC_CFG_ECMD	4
#define DXS_SDD_BASIC_CFG_LEN	20
#define DXS_SDD_RING_CFG_ECMD	5
#define DXS_SDD_RING_CFG_LEN	20
#define DXS_SDD_DCDC_CFG_ECMD	12
#define DXS_SDD_DCDC_CFG_LEN	8
#define DXS_SDD_COEFF_ECMD	13
#define DXS_SDD_COEFF_MAXLEN	28
#define DXS_SDD_OPMODE_ECMD	7
#define DXS_SDD_OPMODE_LEN	4

/* PCM commands. */
#define DXS_PCM_IF_CTRL_ECMD	0
#define DXS_PCM_IF_CTRL_LEN	4
#define DXS_PCM_CH_CTRL_ECMD	1
#define DXS_PCM_CH_CTRL_LEN	4

/* FW version command. */
#define DXS_FW_SYS_VERS_ECMD	6
#define DXS_FW_SYS_VERS_LEN	12

/* Opmode values, matching the OEM DUSLIC line-mode mapping. */
#define DXS_OPMODE_ACTIVE	0
#define DXS_OPMODE_RING		1
#define DXS_OPMODE_STANDBY	2
#define DXS_OPMODE_DISABLED	3
#define DXS_OPMODE_CALIBRATE	6

/* BBD block tags. */
#define BBD_TAG_MASTER		0x000a
#define BBD_TAG_CRAM		0x1001
#define BBD_TAG_CRAM2		0x1020
#define BBD_TAG_RING		0x1003
#define BBD_TAG_BASIC		0x1005
#define BBD_TAG_DCDC		0x1009
#define BBD_TAG_END		0x0000

#define PEF_HOOK_TICK_MS	100
#define PEF_HOOK_DEBOUNCE	2
#define PEF_CMD_TIMEOUT_MS	200
#define PEF_MBX_MAX_BYTES	64

static unsigned int gap_us = 1000;
module_param(gap_us, uint, 0644);
MODULE_PARM_DESC(gap_us, "delay between DXS wrapper bytes in microseconds");

static unsigned int reset_interval_ms = 10;
module_param(reset_interval_ms, uint, 0644);
MODULE_PARM_DESC(reset_interval_ms, "PEF32001 reset pulse length in milliseconds");

static unsigned int ring_on_ms = 1000;
module_param(ring_on_ms, uint, 0644);
MODULE_PARM_DESC(ring_on_ms, "PEF32001 ring cadence on time in milliseconds");

static unsigned int ring_off_ms = 4000;
module_param(ring_off_ms, uint, 0644);
MODULE_PARM_DESC(ring_off_ms, "PEF32001 ring cadence off time in milliseconds");

static bool calibrate = true;
module_param(calibrate, bool, 0644);
MODULE_PARM_DESC(calibrate, "run the DUSLIC line calibration after BBD download");

static char *bbd_name = "DXS_BBD_IBB12.bin";
module_param(bbd_name, charp, 0444);
MODULE_PARM_DESC(bbd_name, "BBD firmware file name (empty to skip)");

static bool reset_zsi;
module_param(reset_zsi, bool, 0644);
MODULE_PARM_DESC(reset_zsi, "also pulse the SCU ZSI reset while probing the PEF");

static bool reset_pcm;
module_param(reset_pcm, bool, 0644);
MODULE_PARM_DESC(reset_pcm, "also pulse the SCU PCM reset while probing the PEF");

static struct an7581_slic *pef_slic;

static int pef_csi_wait(struct an7581_slic *slic, u32 bit)
{
	void __iomem *base = slic->pef_base;
	unsigned int i;

	for (i = 0; i < 20000; i++) {
		if (readl(base + PEF_CSI_CTL) & bit)
			return 0;
		udelay(1);
	}

	return -ETIMEDOUT;
}

static int pef_csi_write(struct an7581_slic *slic, u8 cmd0, u8 cmd1,
			 const void *buf, size_t len)
{
	void __iomem *base = slic->pef_base;
	const u8 *p = buf;
	size_t i;
	u32 ctl;
	int ret;

	writel(cmd0, base + PEF_CSI_TXRX);
	ret = pef_csi_wait(slic, PEF_CSI_CTL_TX_ACK);
	if (ret)
		return ret;
	ctl = readl(base + PEF_CSI_CTL);
	writel(ctl | PEF_CSI_CTL_TX_ACK, base + PEF_CSI_CTL);
	usleep_range(gap_us, gap_us + 100);

	writel(cmd1, base + PEF_CSI_TXRX);
	ret = pef_csi_wait(slic, PEF_CSI_CTL_TX_ACK);
	if (ret)
		return ret;
	ctl = readl(base + PEF_CSI_CTL);
	writel(ctl | PEF_CSI_CTL_TX_ACK, base + PEF_CSI_CTL);
	usleep_range(gap_us, gap_us + 100);

	for (i = 0; i < len; i++) {
		writel(p[i], base + PEF_CSI_TXRX);
		ret = pef_csi_wait(slic, PEF_CSI_CTL_TX_ACK);
		if (ret)
			return ret;
		ctl = readl(base + PEF_CSI_CTL);
		writel(ctl | PEF_CSI_CTL_TX_ACK, base + PEF_CSI_CTL);
		usleep_range(gap_us, gap_us + 100);
	}

	return 0;
}

static int pef_csi_read(struct an7581_slic *slic, u8 cmd0, u8 cmd1,
			void *buf, size_t len)
{
	void __iomem *base = slic->pef_base;
	u8 *p = buf;
	size_t i;
	u32 ctl;
	int ret;

	writel(cmd0, base + PEF_CSI_TXRX);
	ret = pef_csi_wait(slic, PEF_CSI_CTL_TX_ACK);
	if (ret)
		return ret;
	ctl = readl(base + PEF_CSI_CTL);
	writel(ctl | PEF_CSI_CTL_TX_ACK, base + PEF_CSI_CTL);
	usleep_range(gap_us, gap_us + 100);

	writel(cmd1, base + PEF_CSI_TXRX);
	ret = pef_csi_wait(slic, PEF_CSI_CTL_TX_ACK);
	if (ret)
		return ret;
	ctl = readl(base + PEF_CSI_CTL);
	writel(ctl | PEF_CSI_CTL_TX_ACK, base + PEF_CSI_CTL);
	usleep_range(gap_us, gap_us + 100);

	for (i = 0; i < len; i++) {
		ctl = readl(base + PEF_CSI_CTL);
		writel(ctl | PEF_CSI_CTL_READ, base + PEF_CSI_CTL);
		ret = pef_csi_wait(slic, PEF_CSI_CTL_RX_RDY);
		if (ret)
			return ret;
		p[i] = readl(base + PEF_CSI_RX) & 0xff;
		ctl = readl(base + PEF_CSI_CTL);
		writel(ctl | PEF_CSI_CTL_RX_RDY, base + PEF_CSI_CTL);
		usleep_range(gap_us, gap_us + 100);
	}

	return 0;
}

static int pef_reg_read16(struct an7581_slic *slic, u8 reg, u16 *val)
{
	u8 buf[2];
	int ret;

	ret = pef_csi_read(slic, DXS_SPI_HDR_READ, reg, buf, sizeof(buf));
	if (ret)
		return ret;
	*val = get_unaligned_be16(buf);
	return 0;
}

static int pef_reg_write16(struct an7581_slic *slic, u8 reg, u16 val)
{
	u8 buf[2];

	put_unaligned_be16(val, buf);
	return pef_csi_write(slic, DXS_SPI_HDR_WRITE, reg, buf, sizeof(buf));
}

static int pef_dxs_spi_setup(struct an7581_slic *slic)
{
	const u16 cfg = 0x0006; /* SCON mode + 8-bit access */
	unsigned int i, retries = 0;
	int ret;
	u16 val;

	for (i = 0; i < 400; i++) {
		ret = pef_reg_write16(slic, DXS_HOST_CFG, cfg);
		if (ret)
			return ret;
		ret = pef_reg_read16(slic, DXS_HOST_CFG, &val);
		if (ret)
			return ret;
		if (val == cfg)
			return 0;
		if (val != 0xffff) {
			if (++retries >= 3)
				return -EIO;
		}
		msleep(5);
	}

	return -ETIMEDOUT;
}

static int pef_mbx_wait_space(struct an7581_slic *slic, size_t bytes)
{
	unsigned int i;
	u16 len;
	int ret;

	for (i = 0; i < 100; i++) {
		ret = pef_reg_read16(slic, DXS_HOST_LEN, &len);
		if (ret)
			return ret;
		if (((len & 0xff) << 1) >= bytes)
			return 0;
		usleep_range(1000, 2000);
	}

	return -ETIMEDOUT;
}

static int pef_mbx_write_bytes(struct an7581_slic *slic, const u8 *buf,
			       size_t len)
{
	int ret;

	if (!len || (len & 3) || len > PEF_MBX_MAX_BYTES)
		return -EINVAL;

	ret = pef_mbx_wait_space(slic, len);
	if (ret)
		return ret;

	return pef_csi_write(slic, DXS_SPI_HDR_WRITE, DXS_HOST_DATA,
			     buf, len);
}

static int pef_mbx_read(struct an7581_slic *slic, u32 *words,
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

	ret = pef_csi_read(slic, DXS_SPI_HDR_READ, DXS_HOST_DATA, buf,
			   n16 * 2);
	if (ret)
		return ret;

	for (i = 0; i < n16 / 2; i++)
		words[i] = get_unaligned_le32(buf + i * 4);
	*nwords = n16 / 2;
	return 0;
}

static bool pef_is_event(u32 hdr)
{
	return ((hdr >> 24) & 0x1f) == 9 &&
	       ((hdr >> 13) & 0x7) == 1 &&
	       ((hdr >> 8) & 0x1f) == 4;
}

static int pef_opmode_set(struct an7581_slic *slic, u8 opmode);

static void pef_handle_event(struct an7581_slic *slic, const u32 *msg,
			     size_t nwords)
{
	bool offhook;
	u8 evt;

	if (nwords < 2 || !pef_is_event(msg[0]))
		return;

	evt = msg[1] & 0x1f;
	if (evt == 0 || evt == 3 || evt == 5) {
		slic->calib_done = true;
		dev_info(slic->dev, "PEF32001 calibration event %u\n", evt);
		return;
	}
	if (evt != 9 && evt != 10)
		return;

	offhook = evt == 10;
	if (offhook == slic->hook_offhook) {
		slic->hook_streak = 0;
		return;
	}
	if (++slic->hook_streak < PEF_HOOK_DEBOUNCE)
		return;

	slic->hook_streak = 0;
	slic->hook_offhook = offhook;
	slic->hook_changed = true;
	if (offhook && slic->ringing) {
		slic->ringing = false;
		slic->ring_on = false;
		cancel_delayed_work(&slic->ring_work);
		pef_opmode_set(slic, DXS_OPMODE_ACTIVE);
	}
	wake_up_interruptible(&slic->hook_wait);
	if (slic->hook_cb)
		slic->hook_cb(slic->hook_data, offhook);
	dev_info(slic->dev, "PEF32001 hook event: %s\n",
		 offhook ? "offhook" : "onhook");
}

static int pef_cmd_read(struct an7581_slic *slic, u32 hdr,
			u32 *resp, size_t resp_words)
{
	u8 buf[4];
	u32 msg[PEF_MBX_MAX_BYTES / 4];
	size_t i, nwords;
	int ret;

	put_unaligned_le32(hdr | BIT(31), buf);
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
		if (pef_is_event(msg[0])) {
			pef_handle_event(slic, msg, nwords);
			continue;
		}
		if ((msg[0] & 0x7fffffff) == (hdr & 0x7fffffff)) {
			if (nwords > resp_words)
				nwords = resp_words;
			memcpy(resp, msg, nwords * 4);
			return 0;
		}
		dev_dbg(slic->dev, "PEF32001 unexpected outbox %08x\n",
			msg[0]);
	}

	return -ETIMEDOUT;
}

static int pef_cmd_write(struct an7581_slic *slic, u32 hdr,
			 const u32 *payload, size_t payload_words)
{
	u8 buf[PEF_MBX_MAX_BYTES];
	size_t i;

	if (4 + payload_words * 4 > sizeof(buf))
		return -EINVAL;

	put_unaligned_le32(hdr, buf);
	for (i = 0; i < payload_words; i++)
		put_unaligned_le32(payload[i], buf + 4 + i * 4);

	return pef_mbx_write_bytes(slic, buf, 4 + payload_words * 4);
}

static int pef_opmode_set(struct an7581_slic *slic, u8 opmode)
{
	u32 hdr = DXS_HDR(DXS_CMD_SDD, DXS_MOD_SDD, DXS_CHAN_A,
			  DXS_SDD_OPMODE_ECMD, DXS_SDD_OPMODE_LEN);
	u32 payload = (u32)opmode << 16;

	return pef_cmd_write(slic, hdr, &payload, 1);
}

static int pef_read_fw_version(struct an7581_slic *slic)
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

static int pef_bbd_cram(struct an7581_slic *slic, u8 dest, const u8 *data,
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
		put_unaligned_le32(hdr, cmdbuf);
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

static int pef_bbd_ring(struct an7581_slic *slic, const u8 *p)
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

static int pef_bbd_basic(struct an7581_slic *slic, const u8 *p)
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

static int pef_bbd_dcdc(struct an7581_slic *slic, const u8 *p)
{
	u32 hdr = DXS_HDR(DXS_CMD_SDD, DXS_MOD_SDD, DXS_CHAN_A,
			  DXS_SDD_DCDC_CFG_ECMD, DXS_SDD_DCDC_CFG_LEN);
	u32 w[2];

	w[0] = get_unaligned_be16(p + 2) |
	       ((u32)((p[1] >> 0) & 1) << 16) |
	       ((u32)((p[1] >> 1) & 1) << 17) |
	       ((u32)((p[1] >> 2) & 1) << 18) |
	       ((u32)((p[1] >> 3) & 1) << 19) |
	       ((u32)((p[1] >> 4) & 0xf) << 20) |
	       ((u32)(p[0] & 0x0f) << 24) |
	       ((u32)((p[0] >> 4) & 0x0f) << 28);
	w[1] = (u32)p[7] | ((u32)p[6] << 8) |
	       ((u32)p[5] << 16) | ((u32)p[4] << 24);

	return pef_cmd_write(slic, hdr, w, ARRAY_SIZE(w));
}

static int pef_bbd_apply(struct an7581_slic *slic, const u8 *bbd, size_t size)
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

static int pef_bbd_load(struct an7581_slic *slic)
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

static int pef_pcm_if_cfg(struct an7581_slic *slic)
{
	u32 hdr = DXS_HDR(DXS_CMD_EOP, DXS_MOD_PCM, DXS_CHAN_A,
			  DXS_PCM_IF_CTRL_ECMD, DXS_PCM_IF_CTRL_LEN);
	u32 payload;

	/* EN=1, DSEN=1, XOFF=0, DBL=0, XS=rising, RS=rising,
	 * DRV0=full period, SHIFT=none, ROFF=0.
	 */
	payload = BIT(31) | BIT(30) | BIT(21);

	return pef_cmd_write(slic, hdr, &payload, 1);
}

static int pef_pcm_ch_cfg(struct an7581_slic *slic)
{
	u32 hdr = DXS_HDR(DXS_CMD_EOP, DXS_MOD_PCM, DXS_CHAN_A,
			  DXS_PCM_CH_CTRL_ECMD, DXS_PCM_CH_CTRL_LEN);
	u32 payload;

	/* RTS=XTS=4, COD=16-bit linear, WIDE=8 kHz, EN=1. */
	payload = 4 | (4 << 8) | BIT(31);

	return pef_cmd_write(slic, hdr, &payload, 1);
}

static int pef_pcm_ch_disable(struct an7581_slic *slic)
{
	u32 hdr = DXS_HDR(DXS_CMD_EOP, DXS_MOD_PCM, DXS_CHAN_A,
			  DXS_PCM_CH_CTRL_ECMD, DXS_PCM_CH_CTRL_LEN);
	u32 payload = 4 | (4 << 8);

	return pef_cmd_write(slic, hdr, &payload, 1);
}

static int pef_pcm_if_disable(struct an7581_slic *slic)
{
	u32 hdr = DXS_HDR(DXS_CMD_EOP, DXS_MOD_PCM, DXS_CHAN_A,
			  DXS_PCM_IF_CTRL_ECMD, DXS_PCM_IF_CTRL_LEN);
	u32 payload = 0;

	return pef_cmd_write(slic, hdr, &payload, 1);
}

static void pef_hook_work(struct work_struct *work)
{
	struct an7581_slic *slic = container_of(to_delayed_work(work),
						struct an7581_slic,
						hook_work);
	u32 msg[PEF_MBX_MAX_BYTES / 4];
	size_t nwords;
	int ret;

	if (!slic->pef_ready)
		return;

	mutex_lock(&slic->lock);
	for (;;) {
		ret = pef_mbx_read(slic, msg, ARRAY_SIZE(msg), &nwords);
		if (ret == -EAGAIN)
			break;
		if (ret)
			break;
		if (!nwords)
			break;
		if (pef_is_event(msg[0]))
			pef_handle_event(slic, msg, nwords);
	}
	mutex_unlock(&slic->lock);

	if (slic->pef_ready)
		schedule_delayed_work(&slic->hook_work,
				      msecs_to_jiffies(PEF_HOOK_TICK_MS));
}

static void pef_ring_work(struct work_struct *work)
{
	struct an7581_slic *slic = container_of(to_delayed_work(work),
						struct an7581_slic,
						ring_work);
	unsigned int delay_ms;
	bool on, restart;
	int ret;

	mutex_lock(&slic->lock);
	if (!slic->pef_ready || !slic->ringing) {
		mutex_unlock(&slic->lock);
		return;
	}

	on = !slic->ring_on;
	slic->ring_on = on;
	ret = pef_opmode_set(slic, on ? DXS_OPMODE_RING : DXS_OPMODE_DISABLED);
	if (ret)
		dev_warn(slic->dev, "PEF32001 ring %s failed: %d\n",
			 on ? "on" : "off", ret);

	restart = slic->ringing;
	mutex_unlock(&slic->lock);

	if (restart) {
		delay_ms = on ? slic->pef_ring_on_ms : slic->pef_ring_off_ms;
		delay_ms = clamp(delay_ms, 100U, 10000U);
		schedule_delayed_work(&slic->ring_work,
				      msecs_to_jiffies(delay_ms));
	}
}

static void pef_hook_cb(void *data, bool offhook)
{
	struct fxs_event event = {
		.type = FXS_EV_HOOK,
		.value = offhook,
	};

	fxs_event_push(data, &event);
}

static int pef_calibrate(struct an7581_slic *slic)
{
	u32 msg[PEF_MBX_MAX_BYTES / 4];
	size_t nwords;
	int i, ret;

	if (!calibrate)
		return 0;

	slic->calib_done = false;

	ret = pef_opmode_set(slic, DXS_OPMODE_ACTIVE);
	if (ret)
		return ret;

	/* Drain the active-mode transition event before starting calibration. */
	msleep(50);
	for (;;) {
		ret = pef_mbx_read(slic, msg, ARRAY_SIZE(msg), &nwords);
		if (ret == -EAGAIN || !nwords)
			break;
		if (ret)
			break;
		if (pef_is_event(msg[0]))
			pef_handle_event(slic, msg, nwords);
	}
	slic->calib_done = false;

	ret = pef_opmode_set(slic, DXS_OPMODE_CALIBRATE);
	if (ret)
		return ret;

	for (i = 0; i < 40; i++) {
		for (;;) {
			ret = pef_mbx_read(slic, msg, ARRAY_SIZE(msg), &nwords);
			if (ret == -EAGAIN || !nwords)
				break;
			if (ret)
				break;
			if (pef_is_event(msg[0]))
				pef_handle_event(slic, msg, nwords);
		}
		if (slic->calib_done)
			break;
		msleep(50);
	}

	if (slic->calib_done)
		dev_info(slic->dev, "PEF32001 calibration complete\n");
	else
		dev_warn(slic->dev, "PEF32001 calibration timed out\n");

	return pef_opmode_set(slic, DXS_OPMODE_ACTIVE);
}

static int pef_hw_init(struct an7581_slic *slic)
{
	void __iomem *base = slic->pef_base;
	u32 val;
	int ret;

	if (slic->pef_reset) {
		gpiod_set_value_cansleep(slic->pef_reset, 0);
		msleep(slic->pef_reset_ms);
		gpiod_set_value_cansleep(slic->pef_reset, 1);
		msleep(slic->pef_reset_ms);
	}

	if (slic->pef_chip_scu) {
		ret = regmap_update_bits(slic->pef_chip_scu,
					 PEF_CHIP_SCU_CLKSRC,
					 PEF_CHIP_SCU_CLKSRC_MASK,
					 PEF_CHIP_SCU_CLKSRC_VAL);
		if (ret)
			return ret;
		ret = regmap_update_bits(slic->pef_chip_scu,
					 PEF_CHIP_SCU_PINMUX,
					 PEF_CHIP_SCU_PINMUX_MASK,
					 PEF_CHIP_SCU_PINMUX_VAL);
		if (ret)
			return ret;
	}

	if (slic->pef_np_scu) {
		ret = regmap_update_bits(slic->pef_np_scu,
					 PEF_NP_SCU_IFACE_MODE, 0xf, 0x5);
		if (ret)
			return ret;
	}

	val = readl(base + PEF_CSI_CFG);
	writel((val & PEF_CSI_CFG_MASK) | PEF_CSI_CFG_VAL,
	       base + PEF_CSI_CFG);
	writel(readl(base + PEF_CSI_EN) | PEF_CSI_EN_VAL,
	       base + PEF_CSI_EN);

	if (slic->pef_np_scu) {
		regmap_update_bits(slic->pef_np_scu, PEF_NP_SCU_RESET,
				   PEF_NP_SCU_RESET_CSI, PEF_NP_SCU_RESET_CSI);
		msleep(5);
		regmap_update_bits(slic->pef_np_scu, PEF_NP_SCU_RESET,
				   PEF_NP_SCU_RESET_CSI, 0);
		msleep(5);
		if (reset_zsi) {
			regmap_update_bits(slic->pef_np_scu, PEF_NP_SCU_RESET,
					   PEF_NP_SCU_RESET_ZSI,
					   PEF_NP_SCU_RESET_ZSI);
			msleep(5);
			regmap_update_bits(slic->pef_np_scu, PEF_NP_SCU_RESET,
					   PEF_NP_SCU_RESET_ZSI, 0);
			msleep(5);
		}
		if (reset_pcm) {
			regmap_update_bits(slic->pef_np_scu, PEF_NP_SCU_RESET,
					   PEF_NP_SCU_RESET_PCM,
					   PEF_NP_SCU_RESET_PCM);
			msleep(5);
			regmap_update_bits(slic->pef_np_scu, PEF_NP_SCU_RESET,
					   PEF_NP_SCU_RESET_PCM, 0);
			msleep(5);
		}
	}

	val = readl(base + PEF_CSI_CFG);
	writel((val & PEF_CSI_CFG_MASK) | PEF_CSI_CFG_VAL,
	       base + PEF_CSI_CFG);
	writel(readl(base + PEF_CSI_EN) | PEF_CSI_EN_VAL,
	       base + PEF_CSI_EN);

	ret = pef_dxs_spi_setup(slic);
	if (ret)
		return ret;

	ret = pef_read_fw_version(slic);
	if (ret)
		dev_warn(slic->dev, "PEF32001 FW version read failed: %d\n", ret);

	ret = pef_bbd_load(slic);
	if (ret)
		return ret;

	ret = pef_calibrate(slic);
	if (ret)
		dev_warn(slic->dev, "PEF32001 calibration failed: %d\n", ret);

	return 0;
}

static int pef_probe(struct an7581_slic *slic)
{
	struct platform_device *pdev = to_platform_device(slic->dev);
	int ret;

	if (!an7581_pcm_fxs_ready())
		return -EPROBE_DEFER;

	slic->pef_base = devm_platform_ioremap_resource_byname(pdev, "csi");
	if (IS_ERR(slic->pef_base))
		slic->pef_base = devm_platform_ioremap_resource(pdev, 0);
	if (IS_ERR(slic->pef_base))
		return PTR_ERR(slic->pef_base);

	slic->pef_np_scu = syscon_regmap_lookup_by_phandle(pdev->dev.of_node,
							   "airoha,scu");
	if (IS_ERR(slic->pef_np_scu))
		slic->pef_np_scu = NULL;
	slic->pef_chip_scu = syscon_regmap_lookup_by_phandle(pdev->dev.of_node,
							     "airoha,chip-scu");
	if (IS_ERR(slic->pef_chip_scu))
		slic->pef_chip_scu = NULL;

	slic->pef_reset = devm_gpiod_get_optional(&pdev->dev, "reset",
						  GPIOD_OUT_HIGH);
	if (IS_ERR(slic->pef_reset))
		return PTR_ERR(slic->pef_reset);

	slic->pef_reset_ms = reset_interval_ms;
	of_property_read_u32(pdev->dev.of_node, "reset-interval-ms",
			     &slic->pef_reset_ms);
	if (slic->pef_reset_ms < 5)
		slic->pef_reset_ms = 5;
	if (slic->pef_reset_ms > 500)
		slic->pef_reset_ms = 500;

	ret = pef_hw_init(slic);
	if (ret)
		return ret;

	slic->pef_ring_on_ms = ring_on_ms;
	slic->pef_ring_off_ms = ring_off_ms;
	INIT_DELAYED_WORK(&slic->hook_work, pef_hook_work);
	INIT_DELAYED_WORK(&slic->ring_work, pef_ring_work);
	pef_slic = slic;
	slic->pef_ready = true;
	dev_info(slic->dev, "PEF32001 ready on CSI1\n");
	return 0;
}

static void pef_remove(struct an7581_slic *slic)
{
	slic->pef_ready = false;
	slic->ringing = false;
	slic->ring_on = false;
	cancel_delayed_work_sync(&slic->ring_work);
	cancel_delayed_work_sync(&slic->hook_work);
	if (pef_slic == slic)
		pef_slic = NULL;
}

static int pef_init(struct fxs_line *line)
{
	struct an7581_slic *slic = pef_slic;
	int ret;

	if (!slic)
		return -ENODEV;

	mutex_lock(&slic->lock);
	ret = pef_pcm_if_cfg(slic);
	if (ret)
		goto out;
	ret = pef_pcm_ch_cfg(slic);
	if (ret)
		goto out;
	ret = pef_opmode_set(slic, DXS_OPMODE_ACTIVE);
	if (ret)
		goto out;

	slic->hook_cb = pef_hook_cb;
	slic->hook_data = line;
	slic->hook_streak = 0;
	slic->ringing = false;
	slic->ring_on = false;
	slic->initialised = true;
	schedule_delayed_work(&slic->hook_work,
			      msecs_to_jiffies(PEF_HOOK_TICK_MS));
out:
	mutex_unlock(&slic->lock);
	return ret;
}

static void pef_exit(struct fxs_line *line)
{
	struct an7581_slic *slic = pef_slic;

	if (!slic)
		return;

	mutex_lock(&slic->lock);
	slic->initialised = false;
	slic->ringing = false;
	slic->ring_on = false;
	if (slic->hook_data == line) {
		slic->hook_cb = NULL;
		slic->hook_data = NULL;
	}
	mutex_unlock(&slic->lock);

	cancel_delayed_work_sync(&slic->ring_work);

	mutex_lock(&slic->lock);
	pef_pcm_ch_disable(slic);
	pef_pcm_if_disable(slic);
	pef_opmode_set(slic, DXS_OPMODE_DISABLED);
	mutex_unlock(&slic->lock);
}

static int pef_set_ring(struct fxs_line *line, bool on)
{
	struct an7581_slic *slic = pef_slic;
	bool start = false;
	int ret = 0;

	if (!slic || !slic->pef_ready)
		return -ENODEV;

	if (!on) {
		mutex_lock(&slic->lock);
		slic->ringing = false;
		slic->ring_on = false;
		mutex_unlock(&slic->lock);

		cancel_delayed_work(&slic->ring_work);

		mutex_lock(&slic->lock);
		ret = pef_opmode_set(slic, slic->hook_offhook ?
				     DXS_OPMODE_ACTIVE : DXS_OPMODE_STANDBY);
		mutex_unlock(&slic->lock);
		return ret;
	}

	mutex_lock(&slic->lock);
	if (!slic->ringing) {
		slic->ringing = true;
		slic->ring_on = false;
		slic->ring_tick = 0;
		start = true;
	}
	mutex_unlock(&slic->lock);

	if (start)
		schedule_delayed_work(&slic->ring_work, 0);

	return 0;
}

static int pef_set_active(struct fxs_line *line, bool on)
{
	struct an7581_slic *slic = pef_slic;
	int ret;

	if (!slic || !slic->pef_ready)
		return -ENODEV;

	mutex_lock(&slic->lock);
	slic->ringing = false;
	slic->ring_on = false;
	ret = pef_opmode_set(slic, on ? DXS_OPMODE_ACTIVE : DXS_OPMODE_STANDBY);
	mutex_unlock(&slic->lock);

	cancel_delayed_work(&slic->ring_work);
	return ret;
}

static int pef_set_profile(struct fxs_line *line,
			   const struct fxs_profile *profile)
{
	struct an7581_slic *slic = pef_slic;
	unsigned int on, off;

	if (!slic)
		return -ENODEV;

	on = profile->ring_cadence_ms;
	off = profile->reserved[0];
	if (!on)
		on = ring_on_ms;
	if (!off)
		off = ring_off_ms;

	on = clamp(on, 100U, 10000U);
	off = clamp(off, 100U, 10000U);

	mutex_lock(&slic->lock);
	slic->pef_ring_on_ms = on;
	slic->pef_ring_off_ms = off;
	mutex_unlock(&slic->lock);

	return 0;
}

static int pef_get_hook(struct fxs_line *line, bool *offhook)
{
	struct an7581_slic *slic = pef_slic;

	if (!slic)
		return -ENODEV;

	mutex_lock(&slic->lock);
	*offhook = slic->hook_offhook;
	mutex_unlock(&slic->lock);
	return 0;
}

static const struct fxs_slic_ops pef_ops = {
	.caps		= FXS_CAP_RING | FXS_CAP_HOOK,
	.init		= pef_init,
	.exit		= pef_exit,
	.set_ring	= pef_set_ring,
	.set_active	= pef_set_active,
	.get_hook	= pef_get_hook,
	.set_profile	= pef_set_profile,
};

const struct fxs_slic_ops *an7581_slic_pef32001_ops(void)
{
	return &pef_ops;
}

int an7581_slic_pef32001_probe(struct an7581_slic *slic)
{
	return pef_probe(slic);
}

void an7581_slic_pef32001_remove(struct an7581_slic *slic)
{
	pef_remove(slic);
}

MODULE_DESCRIPTION("PEF32001 backend for the AN7581 SLIC core");
MODULE_LICENSE("GPL");
