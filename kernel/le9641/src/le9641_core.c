// SPDX-License-Identifier: GPL-2.0-only
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/proc_fs.h>
#include <linux/workqueue.h>

#include "le9641.h"

int le9641_probe(struct slic_chip *slic)
{
	le9641_dbg = slic;
	INIT_DELAYED_WORK(&slic->hook_work, slic_hook_work);
	INIT_DELAYED_WORK(&slic->ring_work, zarlink_ring_work);
	proc_create("le9641", 0644, NULL, &slic_proc_ops);
	schedule_delayed_work(&slic->hook_work, msecs_to_jiffies(HOOK_TICK_MS));
	dev_info(slic->dev, "Microsemi Le9641 backend ready (bus slot %d)\n",
		 slic->bus_slot);
	return 0;
}

void le9641_remove(struct slic_chip *slic)
{
	slic->ringing = false;
	slic->ring_on = false;
	cancel_delayed_work_sync(&slic->ring_work);
	cancel_delayed_work_sync(&slic->hook_work);
	remove_proc_entry("le9641", NULL);
	le9641_dbg = NULL;
}

int zarlink_init(struct fxs_line *line)
{
	struct slic_chip *slic = fxs_line_get_slic_priv(line);
	int ret;

	if (!slic)
		return -ENODEV;

	mutex_lock(&slic->lock);
	ret = slic_init(slic);
	if (!ret) {
		slic->hook_cb = zarlink_hook_cb;
		slic->hook_data = line;
	}
	mutex_unlock(&slic->lock);

	return ret;
}

void zarlink_exit(struct fxs_line *line)
{
	struct slic_chip *slic = fxs_line_get_slic_priv(line);

	if (!slic)
		return;

	mutex_lock(&slic->lock);
	slic->ringing = false;
	slic->ring_on = false;
	if (slic->hook_data == line) {
		slic->hook_cb = NULL;
		slic->hook_data = NULL;
	}
	mutex_unlock(&slic->lock);

	cancel_delayed_work_sync(&slic->ring_work);
}

const struct fxs_slic_ops zarlink_ops = {
	.caps		= FXS_CAP_RING | FXS_CAP_HOOK,
	.init		= zarlink_init,
	.exit		= zarlink_exit,
	.set_ring	= zarlink_set_ring,
	.set_active	= zarlink_set_active,
	.get_hook	= zarlink_get_hook,
	.set_ring_cadence = zarlink_set_ring_cadence,
};

const struct fxs_slic_ops *le9641_ops(void)
{
	return &zarlink_ops;
}
