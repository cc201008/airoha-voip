/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _LE9641_H
#define _LE9641_H

#include <linux/types.h>
#include "slic_chip.h"

#define VP886_R_EC_WRT			0x4a
#define VP886_R_TXSLOT_WRT		0x40
#define VP886_R_TXSLOT_RD		0x41
#define VP886_R_RXSLOT_WRT		0x42
#define VP886_R_RXSLOT_RD		0x43
#define VP886_R_SIGREG_RD		0x4d
#define VP886_R_STATE_WRT		0x56
#define VP886_R_STATE_RD		0x57
#define VP886_R_DEVMODE_RD		0x5f
#define VP886_R_OPFUNC_WRT		0x60
#define VP886_R_GR_WRT			0x82
#define VP886_R_VPGAIN_WRT		0x50
#define VP886_R_OPFUNC_RD		0x61
#define VP886_R_RCNPCN_RD		0x73
#define VP886_R_DCFEED_WRT		0xc6
#define VP886_R_SWCTRL_WRT		0xe6
#define VP886_R_CALCTRL_WRT		0xae

#define VP886_EC_1			0x01
#define VP886_RCN_LE964X		0x08
#define VP886_PCN_LE9641		0x49
#define VP886_PCN_LE9642		0x75

#define VP886_STATE_CODEC		0x20
#define VP886_SS_ACTIVE			0x03
#define VP886_SS_IDLE			0x04
#define VP886_SS_BAL_RING		0x07

#define VP886_SWCTRL_LP			0x05
#define VP886_OPFUNC_LINEAR		0xbf

#define VP886_SIGREG_LEN		4
#define VP886_SIGREG_HOOK		0x01

#define HOOK_TICK_MS		50
#define HOOK_OFFHOOK_TICK_MS	250
#define HOOK_DEBOUNCE		3

#define VP_PROFILE_MPI_LEN		5
#define VP_PROFILE_DATA_START		6

#define LE9642_PCM_CLK_KHZ		2048
#define LE9642_MAX_SLOT			(LE9642_PCM_CLK_KHZ / 64 - 1)

#define slic_stream(slic, ec, what, prof) \
	slic_stream_profile((slic), (ec), (what), (prof), sizeof(prof))

extern struct slic_chip *le9641_dbg;
extern const struct proc_ops slic_proc_ops;

int le9641_detect(struct slic_chip *slic);
int slic_cmd(struct slic_chip *slic, u8 ec, u8 opcode, const u8 *data, size_t len);
int slic_cmd1(struct slic_chip *slic, u8 ec, u8 opcode, u8 v);
int slic_stream_profile(struct slic_chip *slic, u8 ec, const char *what,
			const u8 *profile, size_t profile_len);
int slic_set_feed(struct slic_chip *slic);
int slic_set_state(struct slic_chip *slic, u8 state, bool codec);
int slic_program_slots(struct slic_chip *slic);
int slic_audio_on(struct slic_chip *slic);
int slic_init(struct slic_chip *slic);
int slic_read_hook(struct slic_chip *slic, bool *offhook);
void slic_hook_work(struct work_struct *work);
void zarlink_ring_work(struct work_struct *work);
void zarlink_hook_cb(void *data, bool offhook);
int zarlink_init(struct fxs_line *line);
void zarlink_exit(struct fxs_line *line);
int zarlink_set_ring(struct fxs_line *line, bool on);
int zarlink_set_active(struct fxs_line *line, bool on);
int zarlink_get_hook(struct fxs_line *line, bool *offhook);
int zarlink_set_ring_cadence(struct fxs_line *line,
			     const struct fxs_ring_cadence *cadence);
int le9641_probe(struct slic_chip *slic);
void le9641_remove(struct slic_chip *slic);
const struct fxs_slic_ops *le9641_ops(void);

#endif /* _LE9641_H */
