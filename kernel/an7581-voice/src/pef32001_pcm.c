// SPDX-License-Identifier: GPL-2.0-only
#include <linux/kernel.h>
#include <linux/module.h>

#include "pef32001.h"

int pef_pcm_if_cfg(struct slic_chip *slic)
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

int pef_pcm_ch_cfg(struct slic_chip *slic)
{
	u32 hdr = DXS_HDR(DXS_CMD_EOP, DXS_MOD_PCM, DXS_CHAN_A,
			  DXS_PCM_CH_CTRL_ECMD, DXS_PCM_CH_CTRL_LEN);
	u32 payload;

	/* RTS=XTS=4, COD=16-bit linear, WIDE=8 kHz, EN=1. */
	payload = 4 | (4 << 8) | BIT(31);

	return pef_cmd_write(slic, hdr, &payload, 1);
}

int pef_pcm_ch_disable(struct slic_chip *slic)
{
	u32 hdr = DXS_HDR(DXS_CMD_EOP, DXS_MOD_PCM, DXS_CHAN_A,
			  DXS_PCM_CH_CTRL_ECMD, DXS_PCM_CH_CTRL_LEN);
	u32 payload = 4 | (4 << 8);

	return pef_cmd_write(slic, hdr, &payload, 1);
}

int pef_pcm_if_disable(struct slic_chip *slic)
{
	u32 hdr = DXS_HDR(DXS_CMD_EOP, DXS_MOD_PCM, DXS_CHAN_A,
			  DXS_PCM_IF_CTRL_ECMD, DXS_PCM_IF_CTRL_LEN);
	u32 payload = 0;

	return pef_cmd_write(slic, hdr, &payload, 1);
}

