// SPDX-License-Identifier: GPL-2.0-only
#include <linux/delay.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/workqueue.h>

#include "le9641.h"

int slic_read_hook(struct slic_chip *slic, bool *offhook)
{
	u8 sig[VP886_SIGREG_LEN];
	int ret;

	ret = slic_transport_read(slic->transport, VP886_R_SIGREG_RD,
				  sig, sizeof(sig));
	if (ret)
		return ret;
	*offhook = !!(sig[0] & VP886_SIGREG_HOOK);
	return 0;
}

void slic_hook_work(struct work_struct *work)
{
	struct slic_chip *slic = container_of(work, struct slic_chip,
						 hook_work.work);
	u8 sig[VP886_SIGREG_LEN] = { 0 };
	bool offhook;

	if (slic->initialised) {
		mutex_lock(&slic->lock);

		/*
		 * The ring voltage corrupts the SIGREG hook bit.  Only sample
		 * the hook while the ring cadence is in its silent phase.
		 */
		if (slic->ringing && slic->ring_on) {
			mutex_unlock(&slic->lock);
			goto out;
		}

		if (!slic_transport_read(slic->transport, VP886_R_SIGREG_RD,
					 sig, sizeof(sig))) {
			offhook = !!(sig[0] & VP886_SIGREG_HOOK);
			if (offhook == slic->hook_offhook) {
				slic->hook_streak = 0;
			} else if (++slic->hook_streak >= HOOK_DEBOUNCE) {
				slic->hook_streak = 0;
				slic->hook_offhook = offhook;
				if (offhook && slic->ringing) {
					slic->ringing = false;
					slic->ring_on = false;
					cancel_delayed_work(&slic->ring_work);
					slic_set_state(slic, VP886_SS_IDLE, true);
				}
				slic->hook_changed = true;
				wake_up_interruptible(&slic->hook_wait);
				if (slic->hook_cb)
					slic->hook_cb(slic->hook_data, offhook);
				dev_info(slic->dev, "hook event: %s\n",
					 offhook ? "offhook" : "onhook");
			}
		}
		mutex_unlock(&slic->lock);
	}
out:
	{
		unsigned int tick = HOOK_TICK_MS;

		if (!slic->ringing && slic->hook_offhook)
			tick = HOOK_OFFHOOK_TICK_MS;
		schedule_delayed_work(&slic->hook_work, msecs_to_jiffies(tick));
	}
}

void zarlink_hook_cb(void *data, bool offhook)
{
	struct fxs_event event = {
		.type = FXS_EV_HOOK,
		.value = offhook,
	};

	fxs_event_push(data, &event);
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
