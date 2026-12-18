/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _PEF32001_H
#define _PEF32001_H

#include <linux/types.h>
#include <linux/interrupt.h>
#include "slic.h"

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

/* DTMF receive control (DXS_DTMF_REC_CTRL), EOP command module 6. */
#define DXS_DTMF_MOD		6
#define DXS_DTMF_REC_CTRL_ECMD	4
#define DXS_DTMF_REC_CTRL_LEN	4

/* FW version command. */
#define DXS_FW_SYS_VERS_ECMD	6
#define DXS_FW_SYS_VERS_LEN	12

/* Opmode values, matching the OEM DUSLIC line-mode mapping. */
#define DXS_OPMODE_DISCONNECT	0
#define DXS_OPMODE_RING		1
#define DXS_OPMODE_STANDBY	2
#define DXS_OPMODE_ACTIVE	3
#define DXS_OPMODE_CALIBRATE	6

/* BBD block tags. */
#define BBD_TAG_MASTER		0x000a
#define BBD_TAG_CRAM		0x1001
#define BBD_TAG_CRAM2		0x1020
#define BBD_TAG_RING		0x1003
#define BBD_TAG_BASIC		0x1005
#define BBD_TAG_DCDC		0x1009
#define BBD_TAG_END		0x0000

#define PEF_HOOK_TICK_MS	10
extern unsigned int pef_hook_tick_ms;
#define PEF_CMD_TIMEOUT_MS	3000
#define PEF_MBX_MAX_BYTES	64

int pef_reg_read16(struct slic_chip *slic, u8 reg, u16 *val);
int pef_reg_write16(struct slic_chip *slic, u8 reg, u16 val);
int pef_dxs_spi_setup(struct slic_chip *slic);
int pef_fw_download(struct slic_chip *slic);
int pef_fw_init(struct slic_chip *slic);
int pef_mbx_write_bytes(struct slic_chip *slic, const u8 *buf, size_t len);
int pef_mbx_read(struct slic_chip *slic, u32 *words, size_t max_words,
		 size_t *nwords);
int pef_irq_service(struct slic_chip *slic, u32 *words, size_t max_words,
		    size_t *nwords);
bool pef_is_event(u32 hdr);
size_t pef_scan_outbox(struct slic_chip *slic, const u32 *msg, size_t nwords,
		       u32 *resp, size_t resp_words);
void pef_handle_event(struct slic_chip *slic, const u32 *msg, size_t nwords);
int pef_cmd_read(struct slic_chip *slic, u32 hdr, u32 *resp,
		 size_t resp_words);
int pef_cmd_write(struct slic_chip *slic, u32 hdr, const u32 *payload,
		  size_t payload_words);
int pef_opmode_set(struct slic_chip *slic, u8 opmode);
int pef_dtmf_enable(struct slic_chip *slic, bool on);
int pef_read_fw_version(struct slic_chip *slic);
int pef_bbd_load(struct slic_chip *slic);
void pef_service(struct slic_chip *slic);
int pef_poll_start(struct slic_chip *slic);
void pef_poll_stop(struct slic_chip *slic);
void pef_dtmf_work(struct work_struct *work);
void pef_hook_cb(void *data, bool offhook);
void pef_ring_work(struct work_struct *work);
int pef_set_ring(struct fxs_line *line, bool on);
int pef_set_active(struct fxs_line *line, bool on);
int pef_get_hook(struct fxs_line *line, bool *offhook);
int pef_set_ring_cadence(struct fxs_line *line,
			 const struct fxs_ring_cadence *cadence);
int pef_pcm_if_cfg(struct slic_chip *slic);
int pef_pcm_ch_cfg(struct slic_chip *slic);
int pef_pcm_ch_disable(struct slic_chip *slic);
int pef_pcm_if_disable(struct slic_chip *slic);
int pef_calibrate(struct slic_chip *slic);

int pef32001_probe(struct slic_chip *slic);
void pef32001_remove(struct slic_chip *slic);
const struct fxs_slic_ops *pef32001_ops(void);

#endif /* _PEF32001_H */
