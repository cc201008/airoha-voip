/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _SLIC_CHIP_H
#define _SLIC_CHIP_H

#include <linux/device.h>
#include <linux/mutex.h>
#include <linux/wait.h>
#include <linux/workqueue.h>

#include "slic_core.h"

struct gpio_desc;
struct regmap;

enum slic_chip_type {
	SLIC_CHIP_UNKNOWN = 0,
	SLIC_CHIP_LE9641,
	SLIC_CHIP_LE9642,
	SLIC_CHIP_PEF32001,
};

struct slic_chip {
	struct slic_device slic;
	struct device *dev;
	struct slic_transport *transport;

	struct regmap *pef_np_scu;
	struct regmap *pef_chip_scu;
	struct gpio_desc *pef_reset;
	unsigned int pef_reset_ms;
	bool pef_ready;

	struct mutex lock;
	u8 rcn;
	u8 pcn;
	enum slic_chip_type type;
	bool initialised;

	struct delayed_work hook_work;
	struct delayed_work ring_work;
	wait_queue_head_t hook_wait;
	bool hook_offhook;
	bool hook_changed;
	bool ringing;
	bool ring_on;
	bool calib_done;
	unsigned int pef_ring_on_ms;
	unsigned int pef_ring_off_ms;
	unsigned int ring_tick;
	unsigned int ring_on_ticks;
	unsigned int ring_period_ticks;
	unsigned int hook_streak;
	void (*hook_cb)(void *data, bool offhook);
	void *hook_data;

	const struct fxs_slic_ops *ops;
	int bus_slot;
	bool tx_shift;
};

int pef32001_probe(struct slic_chip *slic);
void pef32001_remove(struct slic_chip *slic);
const struct fxs_slic_ops *pef32001_ops(void);

int le9641_detect(struct slic_chip *slic);
int le9641_probe(struct slic_chip *slic);
void le9641_remove(struct slic_chip *slic);
const struct fxs_slic_ops *le9641_ops(void);

#endif /* _SLIC_CHIP_H */
