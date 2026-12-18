// SPDX-License-Identifier: GPL-2.0-only
#include <linux/delay.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/string.h>

#include "le9641.h"

int slic_cmd(struct slic_chip *slic, u8 ec, u8 opcode,
		    const u8 *data, size_t len)
{
	return slic_transport_write(slic->transport, (ec << 8) | opcode, data, len);
}

int slic_cmd1(struct slic_chip *slic, u8 ec, u8 opcode, u8 v)
{
	return slic_cmd(slic, ec, opcode, &v, 1);
}

int slic_stream_profile(struct slic_chip *slic, u8 ec,
			       const char *what, const u8 *profile,
			       size_t profile_len)
{
	size_t mpi_len = profile[VP_PROFILE_MPI_LEN];
	u8 sel[2] = { VP886_R_EC_WRT, ec };
	int ret;

	if (VP_PROFILE_DATA_START + mpi_len > profile_len)
		return -EINVAL;

	if (ec) {
		ret = slic_transport_write_raw(slic->transport, sel, sizeof(sel));
		if (ret)
			return ret;
	}
	ret = slic_transport_write_raw(slic->transport,
				 profile + VP_PROFILE_DATA_START, mpi_len);
	if (ret)
		dev_err(slic->dev, "profile '%s' failed: %d\n", what, ret);
	return ret;
}

#define slic_stream(slic, ec, what, prof) \
	slic_stream_profile((slic), (ec), (what), (prof), sizeof(prof))

int le9641_detect(struct slic_chip *slic)
{
	u8 id[2];
	int ret;

	ret = slic_transport_read(slic->transport, (VP886_EC_1 << 8) | VP886_R_RCNPCN_RD,
				    id, sizeof(id));
	if (ret)
		return ret;

	slic->rcn = id[0];
	slic->pcn = id[1];

	if (id[0] == VP886_RCN_LE964X && id[1] == VP886_PCN_LE9641) {
		slic->type = SLIC_CHIP_LE9641;
		return 0;
	}
	if (id[0] == VP886_RCN_LE964X && id[1] == VP886_PCN_LE9642) {
		slic->type = SLIC_CHIP_LE9642;
		return 0;
	}

	return -ENODEV;
}

int slic_set_state(struct slic_chip *slic, u8 state, bool codec)
{
	u8 v = state | (codec ? VP886_STATE_CODEC : 0);

	return slic_cmd1(slic, VP886_EC_1, VP886_R_STATE_WRT, v);
}

int slic_program_slots(struct slic_chip *slic)
{
	unsigned int tx = slic->bus_slot;
	int ret;

	if (slic->tx_shift)
		tx = tx ? tx - 1 : LE9642_MAX_SLOT;
	ret = slic_cmd1(slic, VP886_EC_1, VP886_R_TXSLOT_WRT, tx);
	if (ret)
		return ret;
	return slic_cmd1(slic, VP886_EC_1, VP886_R_RXSLOT_WRT, slic->bus_slot);
}

int slic_audio_on(struct slic_chip *slic)
{
	u8 gr[2] = { 0xa8, 0x71 };	/* OEM -6 dB receive gain */
	int ret;

	ret = slic_set_feed(slic);
	if (ret)
		return ret;
	ret = slic_cmd1(slic, VP886_EC_1, VP886_R_OPFUNC_WRT,
			VP886_OPFUNC_LINEAR);
	if (ret)
		return ret;
	ret = slic_program_slots(slic);
	if (ret)
		return ret;
	ret = slic_set_state(slic, VP886_SS_ACTIVE, true);
	if (ret)
		return ret;
	/* Bring-up values that produced an audible PCM path. */
	ret = slic_cmd(slic, VP886_EC_1, VP886_R_GR_WRT, gr, sizeof(gr));
	if (ret)
		return ret;
	return slic_cmd1(slic, VP886_EC_1, VP886_R_VPGAIN_WRT, 0x00);
}

