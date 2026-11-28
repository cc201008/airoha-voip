// SPDX-License-Identifier: GPL-2.0-only
#include <linux/kernel.h>
#include <linux/module.h>

#include "le9641.h"

int zarlink_set_ring(struct fxs_line *line, bool on)
{
	struct slic_chip *slic = fxs_line_get_slic_priv(line);
	int ret;

	if (!slic)
		return -ENODEV;

	mutex_lock(&slic->lock);
	if (on) {
		slic->ringing = true;
		slic->ring_tick = 0;
		slic->ring_on_ticks = RING_ON_MS / RING_TICK_MS;
		slic->ring_period_ticks =
			(RING_ON_MS + RING_OFF_MS) / RING_TICK_MS;
		slic->hook_streak = 0;
		ret = slic_set_state(slic, VP886_SS_BAL_RING, false);
	} else {
		slic->ringing = false;
		slic->hook_streak = 0;
		ret = slic_set_state(slic, VP886_SS_IDLE, true);
	}
	mutex_unlock(&slic->lock);

	return ret;
}

int zarlink_set_active(struct fxs_line *line, bool on)
{
	struct slic_chip *slic = fxs_line_get_slic_priv(line);
	int ret;

	if (!slic)
		return -ENODEV;

	mutex_lock(&slic->lock);
	if (on)
		ret = slic_audio_on(slic);
	else
		ret = slic_set_state(slic, VP886_SS_IDLE, false);
	mutex_unlock(&slic->lock);

	return ret;
}

int zarlink_get_hook(struct fxs_line *line, bool *offhook)
{
	struct slic_chip *slic = fxs_line_get_slic_priv(line);

	if (!slic)
		return -ENODEV;

	mutex_lock(&slic->lock);
	*offhook = slic->hook_offhook;
	mutex_unlock(&slic->lock);

	return 0;
}

const struct fxs_slic_ops zarlink_ops = {
	.caps		= FXS_CAP_RING | FXS_CAP_HOOK,
	.init		= zarlink_init,
	.exit		= zarlink_exit,
	.set_ring	= zarlink_set_ring,
	.set_active	= zarlink_set_active,
	.get_hook	= zarlink_get_hook,
};


const struct fxs_slic_ops *le9641_ops(void)
{
	return &zarlink_ops;
}
