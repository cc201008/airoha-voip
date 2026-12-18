// SPDX-License-Identifier: GPL-2.0-only
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/workqueue.h>

#include "pef32001.h"

void pef_ring_work(struct work_struct *work)
{
	struct slic_chip *slic = container_of(to_delayed_work(work),
						struct slic_chip,
						ring_work);
	unsigned int delay_ms;
	bool on;
	int ret;

	mutex_lock(&slic->lock);
	if (!slic->pef_ready || !slic->ringing) {
		mutex_unlock(&slic->lock);
		return;
	}

	if (!slic_ring_cadence_next(slic, &on, &delay_ms)) {
		slic->ringing = false;
		slic->ring_on = false;
		pef_opmode_set(slic, DXS_OPMODE_STANDBY);
		mutex_unlock(&slic->lock);
		return;
	}

	slic->ring_on = on;
	ret = pef_opmode_set(slic, on ? DXS_OPMODE_RING : DXS_OPMODE_DISCONNECT);
	if (ret)
		dev_warn(slic->dev, "PEF32001 ring %s failed: %d\n",
			 on ? "on" : "off", ret);

	if (slic->ringing)
		schedule_delayed_work(&slic->ring_work,
				      msecs_to_jiffies(clamp(delay_ms, 50U, 10000U)));
	mutex_unlock(&slic->lock);
}

int pef_set_ring_cadence(struct fxs_line *line,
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

int pef_set_ring(struct fxs_line *line, bool on)
{
	struct slic_chip *slic = fxs_line_get_slic_priv(line);
	bool start = false;
	int ret = 0;

	if (!slic || !slic->pef_ready)
		return -ENODEV;

	if (!on) {
		mutex_lock(&slic->lock);
		slic->ringing = false;
		slic->ring_on = false;
		mutex_unlock(&slic->lock);

		cancel_delayed_work_sync(&slic->ring_work);

		mutex_lock(&slic->lock);
		ret = pef_opmode_set(slic, slic->hook_offhook ?
				     DXS_OPMODE_ACTIVE : DXS_OPMODE_STANDBY);
		mutex_unlock(&slic->lock);
		return ret;
	}

	mutex_lock(&slic->lock);
	if (!slic->ringing) {
		slic->ringing = true;
		slic->ring_on = false;
		slic_ring_cadence_reset(slic);
		start = true;
	}
	mutex_unlock(&slic->lock);

	if (start)
		schedule_delayed_work(&slic->ring_work, 0);

	return 0;
}

int pef_set_active(struct fxs_line *line, bool on)
{
	struct slic_chip *slic = fxs_line_get_slic_priv(line);
	int ret;

	if (!slic || !slic->pef_ready)
		return -ENODEV;

	mutex_lock(&slic->lock);
	slic->ringing = false;
	slic->ring_on = false;
	mutex_unlock(&slic->lock);

	cancel_delayed_work_sync(&slic->ring_work);

	mutex_lock(&slic->lock);
	ret = pef_opmode_set(slic, on ? DXS_OPMODE_ACTIVE : DXS_OPMODE_STANDBY);
	mutex_unlock(&slic->lock);

	return ret;
}
