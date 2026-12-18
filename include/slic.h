/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _SLIC_H
#define _SLIC_H

#include <linux/device.h>
#include <linux/list.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/notifier.h>
#include <linux/of.h>
#include <linux/timer.h>
#include <linux/types.h>
#include <linux/wait.h>
#include <linux/workqueue.h>

#include "fxs.h"

struct slic_transport;

struct slic_transport_ops {
	int (*read)(void *priv, u32 addr, void *buf, size_t len);
	int (*write)(void *priv, u32 addr, const void *buf, size_t len);
	int (*write_raw)(void *priv, const void *buf, size_t len);
	int (*enable)(void *priv);
};

struct slic_device {
	struct device *dev;
	struct slic_transport *transport;
	const struct fxs_slic_ops *fxs_ops;
	void *fxs_priv;
	struct list_head list;
};

struct slic_pcm_ops {
	bool (*ready)(void *priv);
};

#define SLIC_EVENT_DEVICE_ADD		1
#define SLIC_EVENT_DEVICE_REMOVE	2

struct slic_transport *slic_register_transport(struct device_node *np,
					       const struct slic_transport_ops *ops,
					       void *priv,
					       struct module *owner);
void slic_unregister_transport(struct slic_transport *transport);
struct slic_transport *slic_get_transport(struct device_node *np);
void slic_put_transport(struct slic_transport *transport);

int slic_transport_read(struct slic_transport *transport, u32 addr,
			void *buf, size_t len);
int slic_transport_write(struct slic_transport *transport, u32 addr,
			 const void *buf, size_t len);
int slic_transport_write_raw(struct slic_transport *transport,
			     const void *buf, size_t len);
int slic_transport_enable(struct slic_transport *transport);

int slic_register_device(struct slic_device *slic);
void slic_unregister_device(struct slic_device *slic);

int slic_register_notifier(struct notifier_block *nb);
int slic_unregister_notifier(struct notifier_block *nb);

int slic_register_pcm(const struct slic_pcm_ops *ops, void *priv);
void slic_unregister_pcm(const struct slic_pcm_ops *ops);
bool slic_pcm_ready(void);

struct gpio_desc;
struct regmap;
struct task_struct;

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
	struct work_struct dtmf_work;
	wait_queue_head_t hook_wait;
	bool hook_offhook;
	bool hook_changed;
	bool dtmf_want;
	bool dtmf_on;
	bool ringing;
	bool ring_on;
	bool calib_done;
	bool calib_pending;
	struct fxs_ring_cadence ring_cadence;
	unsigned int ring_cadence_index;
	bool ring_cadence_on;
	unsigned int hook_streak;
	void (*hook_cb)(void *data, bool offhook);
	void *hook_data;
	int irq;
	int irq_gpio;
	bool irq_driven;
	struct timer_list pef_poll_timer;
	struct task_struct *pef_poll_thread;
	wait_queue_head_t pef_poll_wait;
	bool pef_poll_pending;

	const struct fxs_slic_ops *ops;
	int bus_slot;
	bool tx_shift;
};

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

#endif /* _SLIC_H */
