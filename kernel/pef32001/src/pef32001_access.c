// SPDX-License-Identifier: GPL-2.0-only
#include <linux/delay.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/string.h>
#include <linux/unaligned.h>

#include "pef32001.h"

/*
 * DATA is read with the OEM CSI latency byte: the transport discards one
 * leading byte, then the first byte in the buffer is already FIFO data.
 */
static int pef_data_read(struct slic_chip *slic, u8 *buf, size_t len)
{
	u8 raw[4];
	int ret;

	if (!len || len > sizeof(raw))
		return -EINVAL;

	/*
	 * The transport drains the full ten-byte CSI frame; DATA only ever
	 * carries one 32-bit word per read, like OEM RegReadMulti(0x14).
	 */
	ret = slic_transport_read(slic->transport, DXS_HOST_DATA, raw, len);
	if (ret)
		return ret;

	memcpy(buf, raw, len);
	return 0;
}

int pef_reg_read16(struct slic_chip *slic, u8 reg, u16 *val)
{
	u8 buf[2];
	int ret;

	ret = slic_transport_read(slic->transport, reg, buf, sizeof(buf));
	if (ret)
		return ret;
	*val = get_unaligned_be16(buf);
	return 0;
}

static int pef_reg_read_len(struct slic_chip *slic, u16 *val)
{
	return pef_reg_read16(slic, DXS_HOST_LEN, val);
}

int pef_reg_write16(struct slic_chip *slic, u8 reg, u16 val)
{
	/*
	 * OEM dxs_spi_write() pads a two-byte non-DATA write to four bytes
	 * by duplicating the 16-bit word, then swaps bytes inside each word.
	 */
	u8 buf[4] = { val >> 8, val & 0xff, val >> 8, val & 0xff };

	return slic_transport_write(slic->transport, reg, buf, sizeof(buf));
}

static void pef_dump_regs(struct slic_chip *slic, const char *tag)
{
	u16 cfg = 0, ien1 = 0, ien2 = 0, bcfg = 0, binf = 0;
	u16 len = 0, int1 = 0, int2 = 0;

	if (pef_reg_read16(slic, DXS_HOST_CFG, &cfg) ||
	    pef_reg_read16(slic, DXS_HOST_IEN1, &ien1) ||
	    pef_reg_read16(slic, DXS_HOST_IEN2, &ien2) ||
	    pef_reg_read16(slic, DXS_HOST_BCFG, &bcfg) ||
	    pef_reg_read16(slic, DXS_HOST_BINF, &binf) ||
	    pef_reg_read_len(slic, &len) ||
	    pef_reg_read16(slic, DXS_HOST_INT1, &int1) ||
	    pef_reg_read16(slic, DXS_HOST_INT2, &int2))
		return;

	dev_dbg(slic->dev,
		"%s CFG=%04x IEN1=%04x IEN2=%04x BCFG=%04x BINF=%04x LEN=%04x INT1=%04x INT2=%04x\n",
		tag, cfg, ien1, ien2, bcfg, binf, len, int1, int2);
}

/*
 * OEM dxs_spi_setup(): write HOST_CFG=6 and read it back.  This is the
 * only host-interface handshake; BCFG/CFG=0x84 belongs to the explicit
 * controller reset in the firmware download path.
 */
int pef_dxs_spi_setup(struct slic_chip *slic)
{
	unsigned int i;
	u16 val = 0;
	int ret;

	for (i = 0; i < 400; i++) {
		ret = pef_reg_write16(slic, DXS_HOST_CFG, 0x0006);
		if (ret)
			return ret;
		ret = pef_reg_read16(slic, DXS_HOST_CFG, &val);
		if (ret)
			return ret;
		if (val == 0x0006)
			break;
		msleep(5);
	}

	if (val != 0x0006) {
		dev_err(slic->dev,
			"PEF32001 SPI setup handshake failed (CFG=%04x)\n",
			val);
		return -EIO;
	}

	pef_dump_regs(slic, "post-handshake");
	return 0;
}

static int pef_mbx_wait_space(struct slic_chip *slic, size_t bytes)
{
	unsigned int i;
	u16 len;
	int ret;

	for (i = 0; i < 1000; i++) {
		ret = pef_reg_read_len(slic, &len);
		if (ret)
			return ret;
		if (((len & 0x7f) << 1) >= bytes)
			return 0;
		/*
		 * OEM dxs_cmdWrite() polls with a 50 us delay.  usleep_range()
		 * can sleep for milliseconds here and miss the PEF's short
		 * free-space window.
		 */
		udelay(50);
	}

	return -ETIMEDOUT;
}

int pef_mbx_write_bytes(struct slic_chip *slic, const u8 *buf,
			       size_t len)
{
	size_t i;
	int ret;

	if (!len || (len & 3) || len > PEF_MBX_MAX_BYTES)
		return -EINVAL;

	ret = pef_mbx_wait_space(slic, len);
	if (ret)
		return ret;

	/*
	 * The DXS mailbox data register accepts one 32-bit word per SPI
	 * transaction, exactly like OEM DXS_RegWriteMulti(0x14, ...).
	 */
	for (i = 0; i < len; i += 4) {
		ret = slic_transport_write(slic->transport, DXS_HOST_DATA,
					   buf + i, 4);
		if (ret)
			return ret;
	}

	return 0;
}

static int pef_read_ints(struct slic_chip *slic, u16 *int1, u16 *int2)
{
	/*
	 * Read the two status words separately.  A four-byte CSI read
	 * returns the first 16-bit register twice on this hardware
	 * (MF test: raw=08000800 -> 0800/0800 instead of 0800/0000), so it
	 * cannot be used for INT1/INT2.
	 */
	int ret = pef_reg_read16(slic, DXS_HOST_INT1, int1);

	if (ret)
		return ret;
	return pef_reg_read16(slic, DXS_HOST_INT2, int2);
}

static int pef_outbox_drain(struct slic_chip *slic, u32 *words,
			    size_t max_words, size_t *nwords)
{
	u8 buf[PEF_MBX_MAX_BYTES];
	size_t total = 0;
	int ret, pass;

	/*
	 * OEM DXS_ObxRead(): HOST_LEN high byte is the outbox length in
	 * bytes.  DATA is read with DXS_RegReadMulti(), which uses the same
	 * ten-byte CSI transaction and parses from byte 1.
	 */
	for (pass = 0; pass < 16; pass++) {
		u16 len;
		size_t i, nbytes, count;

		ret = pef_reg_read_len(slic, &len);
		if (ret)
			return ret;

		nbytes = ((len >> 8) & 0xff) * 2;
		if (!nbytes)
			break;
		if (nbytes > sizeof(buf))
			return -EIO;

		for (i = 0; i < nbytes; i += 4) {
			size_t n = nbytes - i;

			if (n > 4)
				n = 4;
			ret = pef_data_read(slic, buf + i, n);
			if (ret)
				return ret;
		}

		/* Outbox words are big-endian on the wire. */
		count = nbytes / 4;
		if (total + count > max_words)
			count = max_words - total;
		for (i = 0; i < count; i++)
			words[total + i] = get_unaligned_be32(buf + i * 4);
		total += count;

		if (total >= max_words)
			break;
	}

	*nwords = total;
	return 0;
}

int pef_mbx_read(struct slic_chip *slic, u32 *words,
		 size_t max_words, size_t *nwords)
{
	u16 int1 = 0, int2 = 0;
	int ret;

	/*
	 * OEM DXS_interrupt_handler(): read INT1/INT2 together so the
	 * outbox interrupt state is valid, and write INT2 back after the
	 * outbox has been drained.
	 */
	if (pef_read_ints(slic, &int1, &int2))
		dev_dbg(slic->dev, "PEF32001 INT read failed\n");

	ret = pef_outbox_drain(slic, words, max_words, nwords);
	if (ret)
		return ret;

	/*
	 * OEM DXS_interrupt_handler(): the service interrupt (INT1 bit 0)
	 * is acknowledged by writing the INT2 value back to register 0x12.
	 * The write happens even when INT2 reads as zero, otherwise the
	 * chip keeps its interrupt line asserted and the PCM/ZSI block
	 * retriggers forever.  INT1 is never written.
	 */
	if (int1 & 0x0001)
		pef_reg_write16(slic, DXS_HOST_INT2, int2);

	if (!*nwords)
		return -EAGAIN;
	return 0;
}

/*
 * OEM DXS_interrupt_handler() for the event path: the host is woken by the
 * PCM/ZSI interrupt, reads INT1 once, and only touches INT2 or the outbox
 * when the chip reports something.  INT1 bit 0 is the service interrupt and
 * bit 11 a pending outbox message.
 */
int pef_irq_service(struct slic_chip *slic, u32 *words, size_t max_words,
		    size_t *nwords)
{
	u16 int1 = 0, int2 = 0;
	int ret;

	ret = pef_reg_read16(slic, DXS_HOST_INT1, &int1);
	if (ret)
		return ret;

	if (int1 & 0x0001) {
		ret = pef_reg_read16(slic, DXS_HOST_INT2, &int2);
		if (ret)
			return ret;
		pef_reg_write16(slic, DXS_HOST_INT2, int2);
	}

	if (!(int1 & 0x0800)) {
		*nwords = 0;
		return -EAGAIN;
	}

	ret = pef_outbox_drain(slic, words, max_words, nwords);
	return ret;
}

bool pef_is_event(u32 hdr)
{
	/* OEM outbox handler checks byte 3 of the little-endian dword. */
	return (hdr >> 24) == 0x09;
}

/*
 * Walk the outbox stream exactly like OEM DXS_outbox_handler(): service
 * messages are dispatched, all other dwords are the response FIFO.
 */
size_t pef_scan_outbox(struct slic_chip *slic, const u32 *msg, size_t nwords,
		       u32 *resp, size_t resp_words)
{
	size_t i = 0, out = 0;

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
		} else if (resp) {
			size_t n = words;

			if (n > resp_words - out)
				n = resp_words - out;
			memcpy(&resp[out], &msg[i], n * 4);
			out += n;
		}

		i += words;
	}

	return out;
}

/*
 * Drain whatever the outbox already holds before issuing a command.  The
 * polled event reader is gated on the INT line, which the firmware only
 * raises for events, so command replies can sit in the FIFO and make the
 * next command time out waiting for host space.
 */
static void pef_drain_outbox(struct slic_chip *slic)
{
	u32 msg[PEF_MBX_MAX_BYTES / 4];
	size_t nwords;
	int ret;

	for (;;) {
		nwords = 0;
		ret = pef_mbx_read(slic, msg, ARRAY_SIZE(msg), &nwords);
		if (ret == -EAGAIN || ret || !nwords)
			break;
		pef_scan_outbox(slic, msg, nwords, NULL, 0);
	}
}

int pef_cmd_read(struct slic_chip *slic, u32 hdr,
			u32 *resp, size_t resp_words)
{
	u8 buf[PEF_MBX_MAX_BYTES];
	u32 msg[PEF_MBX_MAX_BYTES / 4] = { 0 };
	size_t total = 0, expected, nwords = 0;
	unsigned long deadline;
	int ret;

	if (!(hdr & 0xff) || ((hdr & 0xff) & 3))
		return -EINVAL;

	expected = ((hdr & 0xff) + 4) / 4;
	if (expected > resp_words)
		return -EINVAL;

	/*
	 * The OEM outbox handler runs asynchronously and consumes pending
	 * service events.  This driver polls synchronously, so drain them
	 * here before the command response has to share the outbox.
	 */
	for (;;) {
		size_t nw = 0;

		ret = pef_mbx_read(slic, msg, ARRAY_SIZE(msg), &nw);
		if (ret == -EAGAIN)
			break;
		if (ret)
			return ret;
		if (!nw)
			break;
		pef_scan_outbox(slic, msg, nw, NULL, 0);
	}

	/*
	 * OEM DXS_CmdRead(): send only the four-byte header.  The length
	 * byte is the expected response size, not a command payload size.
	 */
	put_unaligned_be32(hdr | BIT(31), buf);
	ret = pef_mbx_write_bytes(slic, buf, 4);
	if (ret)
		return ret;

	deadline = jiffies + msecs_to_jiffies(PEF_CMD_TIMEOUT_MS);
	while (time_before(jiffies, deadline)) {
		size_t got;

		nwords = 0;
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

		got = pef_scan_outbox(slic, msg, nwords,
				      resp ? resp + total : NULL,
				      resp_words - total);
		total += got;
		if (total >= expected) {
			if (total > expected) {
				dev_warn(slic->dev,
					 "PEF32001 outbox overrun %zu/%zu\n",
					 total, expected);
				return -EIO;
			}
			return 0;
		}
		msleep(1);
	}

	{
		u16 hlen = 0, int1 = 0, int2 = 0, stat1 = 0, stat2 = 0;

		pef_reg_read_len(slic, &hlen);
		pef_reg_read16(slic, DXS_HOST_INT1, &int1);
		pef_reg_read16(slic, DXS_HOST_INT2, &int2);
		pef_reg_read16(slic, DXS_HOST_STAT1, &stat1);
		pef_reg_read16(slic, DXS_HOST_STAT2, &stat2);
		dev_err(slic->dev,
			"PEF32001 cmd %08x timeout (LEN=%04x INT1=%04x INT2=%04x STAT1=%04x STAT2=%04x)\n",
			hdr, hlen, int1, int2, stat1, stat2);
		if (nwords)
			dev_err(slic->dev,
				"PEF32001 outbox: %08x %08x %08x %08x\n",
				msg[0], msg[1], msg[2], msg[3]);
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

	pef_drain_outbox(slic);
	return pef_mbx_write_bytes(slic, buf, 4 + payload_words * 4);
}

int pef_opmode_set(struct slic_chip *slic, u8 opmode)
{
	u32 hdr = DXS_HDR(DXS_CMD_SDD, DXS_MOD_SDD, DXS_CHAN_A,
			  DXS_SDD_OPMODE_ECMD, DXS_SDD_OPMODE_LEN);
	/* The opmode byte is payload byte 2 (bit 16 of the first word). */
	u32 payload = (u32)opmode << 16;

	return pef_cmd_write(slic, hdr, &payload, 1);
}

/*
 * OEM DXS_DTMF_REC_CTRL(): prebuilt EOP command 0x0600c404 whose payload
 * word bit 31 enables the DTMF receiver.  The vendor only toggles that
 * bit, so keep the rest of the word at zero.
 */
int pef_dtmf_enable(struct slic_chip *slic, bool on)
{
	u32 hdr = DXS_HDR(DXS_CMD_EOP, DXS_DTMF_MOD, DXS_CHAN_A,
			  DXS_DTMF_REC_CTRL_ECMD, DXS_DTMF_REC_CTRL_LEN);
	u32 payload = on ? 0x80000000u : 0;

	return pef_cmd_write(slic, hdr, &payload, 1);
}

int pef_read_fw_version(struct slic_chip *slic)
{
	u32 hdr = DXS_HDR(DXS_CMD_EOP, DXS_MOD_SYS, DXS_CHAN_A,
			  DXS_FW_SYS_VERS_ECMD, DXS_FW_SYS_VERS_LEN);
	u32 resp[4] = { 0, 0, 0, 0 };
	u8 b[16];
	u8 dev, maj, min, hf;
	int ret;

	ret = pef_cmd_read(slic, hdr, resp, ARRAY_SIZE(resp));
	if (ret)
		return ret;

	/*
	 * The vendor copies FIFO dwords into the response buffer, so the
	 * buffer is native little-endian bytes: byte 4 is the low byte of
	 * resp[1], not its big-endian high byte.
	 */
	memcpy(b, resp, sizeof(b));

	/* Vendor DXS_ReadFwVersion: device id is byte 4, version bytes 9-11. */
	dev = b[4] & 0x1f;
	maj = b[11];
	min = b[10];
	hf = b[9];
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
		dev_warn(slic->dev, "PEF32001: expected chip 0x0c, got 0x%x\n",
			 dev);

	return 0;
}
