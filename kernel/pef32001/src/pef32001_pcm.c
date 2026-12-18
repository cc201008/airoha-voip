// SPDX-License-Identifier: GPL-2.0-only
#include <linux/kernel.h>
#include <linux/module.h>

#include "pef32001.h"

int pef_pcm_if_cfg(struct slic_chip *slic)
{
	u32 hdr = DXS_HDR(DXS_CMD_EOP, DXS_MOD_PCM, DXS_CHAN_A,
			  DXS_PCM_IF_CTRL_ECMD, DXS_PCM_IF_CTRL_LEN);
	u32 payload;

	/*
	 * Vendor cvp_sip PCM IF config (ifx_tapi_pcm_if_cfg):
	 * mode=0, clock=4, TX offset=7 (bits 24-26), RX offset=1 (bits
	 * 16-18), TX slope rising (bit 22 = 0), RX slope falling (bit 21 =
	 * 0), clock double=0, EN=1 (bit 31).  These values keep PEF audio
	 * clean while the CSI polling path runs every 10 ms.
	 */
	payload = BIT(31) | (7u << 24) | (1u << 16);

	return pef_cmd_write(slic, hdr, &payload, 1);
}

int pef_pcm_ch_cfg(struct slic_chip *slic)
{
	u32 hdr = DXS_HDR(DXS_CMD_EOP, DXS_MOD_PCM, DXS_CHAN_A,
			  DXS_PCM_CH_CTRL_ECMD, DXS_PCM_CH_CTRL_LEN);
	u32 payload;

	/*
	 * Vendor cvp_sip AN7583 channel 0 config: TX slot 3, RX slot 4,
	 * EN=1.  The payload word is 0x80000304 on the wire.
	 */
	payload = BIT(31) | 4u | (3u << 8);

	return pef_cmd_write(slic, hdr, &payload, 1);
}

int pef_pcm_ch_disable(struct slic_chip *slic)
{
	u32 hdr = DXS_HDR(DXS_CMD_EOP, DXS_MOD_PCM, DXS_CHAN_A,
			  DXS_PCM_CH_CTRL_ECMD, DXS_PCM_CH_CTRL_LEN);
	u32 payload = 4u | (3u << 8);

	return pef_cmd_write(slic, hdr, &payload, 1);
}

int pef_pcm_if_disable(struct slic_chip *slic)
{
	u32 hdr = DXS_HDR(DXS_CMD_EOP, DXS_MOD_PCM, DXS_CHAN_A,
			  DXS_PCM_IF_CTRL_ECMD, DXS_PCM_IF_CTRL_LEN);
	u32 payload = 0;

	return pef_cmd_write(slic, hdr, &payload, 1);
}
