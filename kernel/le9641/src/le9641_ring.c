// SPDX-License-Identifier: GPL-2.0-only
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/workqueue.h>

#include "le9641.h"

int zarlink_set_ring_cadence(struct fxs_line *line,
			     const struct fxs_ring_cadence *cadence)
{
	struct slic_chip *slic = fxs_line_get_slic_priv(line);

	if (!slic)
		return -ENODEV;
	if (!cadence->components ||
	    cadence->components > FXS_RING_CADENCE_MAX)
		return -EINVAL;

	mutex_lock(&slic->lock);
	slic_ring_cadence_set(slic, cadence);
	mutex_unlock(&slic->lock);

	return 0;
}

void zarlink_ring_work(struct work_struct *work)
{
	struct slic_chip *slic = container_of(to_delayed_work(work),
						struct slic_chip,
						ring_work);
	unsigned int delay_ms;
	bool on;
	int ret;

	mutex_lock(&slic->lock);
	if (!slic->initialised || !slic->ringing) {
		mutex_unlock(&slic->lock);
		return;
	}

	if (!slic_ring_cadence_next(slic, &on, &delay_ms)) {
		slic->ringing = false;
		slic->ring_on = false;
		slic_set_state(slic, VP886_SS_IDLE, true);
		mutex_unlock(&slic->lock);
		return;
	}

	slic->ring_on = on;
	ret = slic_set_state(slic, on ? VP886_SS_BAL_RING : VP886_SS_IDLE, !on);
	if (ret)
		dev_warn(slic->dev, "ring %s failed: %d\n",
			 on ? "on" : "off", ret);

	if (slic->ringing)
		schedule_delayed_work(&slic->ring_work,
				      msecs_to_jiffies(clamp(delay_ms, 50U, 10000U)));
	mutex_unlock(&slic->lock);
}

int zarlink_set_ring(struct fxs_line *line, bool on)
{
	struct slic_chip *slic = fxs_line_get_slic_priv(line);
	bool start = false;
	int ret = 0;

	if (!slic)
		return -ENODEV;

	if (on) {
		mutex_lock(&slic->lock);
		if (!slic->ringing) {
			slic->ringing = true;
			slic->ring_on = false;
			slic->hook_streak = 0;
			slic_ring_cadence_reset(slic);
			start = true;
		}
		mutex_unlock(&slic->lock);

		if (start)
			schedule_delayed_work(&slic->ring_work, 0);
		return 0;
	}

	mutex_lock(&slic->lock);
	slic->ringing = false;
	slic->ring_on = false;
	slic->hook_streak = 0;
	mutex_unlock(&slic->lock);

	cancel_delayed_work_sync(&slic->ring_work);

	mutex_lock(&slic->lock);
	ret = slic_set_state(slic, VP886_SS_IDLE, true);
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
	slic->ringing = false;
	slic->ring_on = false;
	mutex_unlock(&slic->lock);

	cancel_delayed_work_sync(&slic->ring_work);

	mutex_lock(&slic->lock);
	if (on)
		ret = slic_audio_on(slic);
	else
		ret = slic_set_state(slic, VP886_SS_IDLE, false);
	mutex_unlock(&slic->lock);

	return ret;
}
