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
	proc_create("le9641", 0644, NULL, &slic_proc_ops);
	schedule_delayed_work(&slic->hook_work, msecs_to_jiffies(50));
	dev_info(slic->dev, "Zarlink backend ready (bus slot %d)\n",
		 slic->bus_slot);
	return 0;
}

void le9641_remove(struct slic_chip *slic)
{
	cancel_delayed_work_sync(&slic->hook_work);
	remove_proc_entry("le9641", NULL);
	le9641_dbg = NULL;
}


