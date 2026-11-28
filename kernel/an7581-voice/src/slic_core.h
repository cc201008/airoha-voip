/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _SLIC_CORE_H
#define _SLIC_CORE_H

#include <linux/device.h>
#include <linux/module.h>
#include <linux/notifier.h>
#include <linux/of.h>
#include <linux/types.h>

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

#endif /* _SLIC_CORE_H */
