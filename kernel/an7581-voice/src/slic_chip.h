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
	struct fxs_ring_cadence ring_cadence;
	unsigned int ring_cadence_index;
	bool ring_cadence_on;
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

static inline void slic_ring_cadence_reset(struct slic_chip *slic)
{
	slic->ring_cadence_index = 0;
	slic->ring_cadence_on = false;
}

static inline void slic_ring_cadence_set(struct slic_chip *slic,
					 const struct fxs_ring_cadence *cadence)
{
	slic->ring_cadence = *cadence;
	slic_ring_cadence_reset(slic);
}

/*
 * Return the next ring phase.  The first call after reset returns on=true
 * for component 0; the next returns on=false for its off time, then moves to
 * the next component.
 */
static inline bool slic_ring_cadence_next(struct slic_chip *slic, bool *on,
					  unsigned int *delay_ms)
{
	const struct fxs_ring_cadence *cadence = &slic->ring_cadence;
	const struct fxs_ring_component *component;

	if (!cadence->components ||
	    cadence->components > FXS_RING_CADENCE_MAX)
		return false;
	if (slic->ring_cadence_index >= cadence->components)
		slic->ring_cadence_index = 0;

	component = &cadence->component[slic->ring_cadence_index];
	if (!slic->ring_cadence_on) {
		*on = true;
		*delay_ms = component->on_ms;
		slic->ring_cadence_on = true;
	} else {
		*on = false;
		*delay_ms = component->off_ms;
		slic->ring_cadence_on = false;
		slic->ring_cadence_index++;
		if (slic->ring_cadence_index >= cadence->components)
			slic->ring_cadence_index = 0;
	}

	return true;
}

#endif /* _SLIC_CHIP_H */
