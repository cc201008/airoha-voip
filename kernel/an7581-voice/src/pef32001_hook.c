// SPDX-License-Identifier: GPL-2.0-only
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/workqueue.h>

#include "pef32001.h"

void pef_handle_event(struct slic_chip *slic, const u32 *msg, size_t nwords)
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

/*
 * Walk a DXS outbox read.  The firmware can pack several messages into one
 * mailbox read; each message is a four-byte header followed by the payload
 * whose length is encoded in the header low byte.  Handle every event and
 * return whether the wanted reply was found.
 */
void pef_hook_work(struct work_struct *work)
{
	struct slic_chip *slic = container_of(to_delayed_work(work),
						struct slic_chip,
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
		pef_scan_outbox(slic, msg, nwords, 0, NULL, 0);
	}
	mutex_unlock(&slic->lock);

	if (slic->pef_ready)
		schedule_delayed_work(&slic->hook_work,
				      msecs_to_jiffies(PEF_HOOK_TICK_MS));
}

void pef_hook_cb(void *data, bool offhook)
{
	struct fxs_event event = {
		.type = FXS_EV_HOOK,
		.value = offhook,
	};

	fxs_event_push(data, &event);
}

int pef_get_hook(struct fxs_line *line, bool *offhook)
{
	struct slic_chip *slic = fxs_line_get_slic_priv(line);

	if (!slic)
		return -ENODEV;

	mutex_lock(&slic->lock);
	*offhook = slic->hook_offhook;
	mutex_unlock(&slic->lock);
	return 0;
}
