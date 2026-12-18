// SPDX-License-Identifier: GPL-2.0-only
/*
 * Generic SLIC core.
 *
 * Transport drivers register a bus implementation keyed by their device
 * tree node.  Chip drivers resolve that node through a phandle, create a
 * slic_device and register it here.  The FXS provider only consumes the
 * registered devices; it never looks at the board or the transport type.
 */

#include <linux/device.h>
#include <linux/list.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/notifier.h>
#include <linux/of.h>
#include <linux/refcount.h>
#include <linux/slab.h>

#include "slic.h"

struct slic_transport {
	struct device_node *np;
	const struct slic_transport_ops *ops;
	void *priv;
	struct module *owner;
	refcount_t refs;
	struct list_head list;
};

static LIST_HEAD(slic_transports);
static DEFINE_MUTEX(slic_transports_lock);

struct slic_transport *slic_register_transport(struct device_node *np,
					       const struct slic_transport_ops *ops,
					       void *priv,
					       struct module *owner)
{
	struct slic_transport *transport;

	if (!np || !ops || !ops->read || !ops->write)
		return ERR_PTR(-EINVAL);

	/*
	 * Do not take the owner reference here.  A transport registers from
	 * its own module's probe, so try_module_get(THIS_MODULE) would pin the
	 * module forever and delete_module() could never unload it.  The owner
	 * is pinned per consumer in slic_get_transport() instead.
	 */
	transport = kzalloc(sizeof(*transport), GFP_KERNEL);
	if (!transport)
		return ERR_PTR(-ENOMEM);

	transport->np = of_node_get(np);
	transport->ops = ops;
	transport->priv = priv;
	transport->owner = owner;
	refcount_set(&transport->refs, 1);

	mutex_lock(&slic_transports_lock);
	list_add_tail(&transport->list, &slic_transports);
	mutex_unlock(&slic_transports_lock);

	return transport;
}
EXPORT_SYMBOL_GPL(slic_register_transport);

void slic_put_transport(struct slic_transport *transport)
{
	if (!transport)
		return;

	if (transport->owner)
		module_put(transport->owner);

	if (refcount_dec_and_test(&transport->refs)) {
		of_node_put(transport->np);
		kfree(transport);
	}
}
EXPORT_SYMBOL_GPL(slic_put_transport);

void slic_unregister_transport(struct slic_transport *transport)
{
	if (!transport)
		return;

	mutex_lock(&slic_transports_lock);
	list_del(&transport->list);
	mutex_unlock(&slic_transports_lock);

	/*
	 * Drop the registration reference without touching the owner: the
	 * owner was never pinned at registration time.  Consumer references
	 * (taken in slic_get_transport) keep the owner pinned until their
	 * matching slic_put_transport().
	 */
	if (refcount_dec_and_test(&transport->refs)) {
		of_node_put(transport->np);
		kfree(transport);
	}
}
EXPORT_SYMBOL_GPL(slic_unregister_transport);

struct slic_transport *slic_get_transport(struct device_node *np)
{
	struct slic_transport *transport;

	if (!np)
		return NULL;

	mutex_lock(&slic_transports_lock);
	list_for_each_entry(transport, &slic_transports, list) {
		if (transport->np != np)
			continue;

		if (transport->owner && !try_module_get(transport->owner))
			break;

		refcount_inc(&transport->refs);
		mutex_unlock(&slic_transports_lock);
		return transport;
	}
	mutex_unlock(&slic_transports_lock);

	return NULL;
}
EXPORT_SYMBOL_GPL(slic_get_transport);

int slic_transport_read(struct slic_transport *transport, u32 addr,
			void *buf, size_t len)
{
	if (!transport || !transport->ops->read)
		return -ENODEV;

	return transport->ops->read(transport->priv, addr, buf, len);
}
EXPORT_SYMBOL_GPL(slic_transport_read);

int slic_transport_write(struct slic_transport *transport, u32 addr,
			 const void *buf, size_t len)
{
	if (!transport || !transport->ops->write)
		return -ENODEV;

	return transport->ops->write(transport->priv, addr, buf, len);
}
EXPORT_SYMBOL_GPL(slic_transport_write);

int slic_transport_write_raw(struct slic_transport *transport,
			     const void *buf, size_t len)
{
	if (!transport || !transport->ops->write_raw)
		return -EOPNOTSUPP;

	return transport->ops->write_raw(transport->priv, buf, len);
}
EXPORT_SYMBOL_GPL(slic_transport_write_raw);

int slic_transport_enable(struct slic_transport *transport)
{
	if (!transport || !transport->ops->enable)
		return 0;

	return transport->ops->enable(transport->priv);
}
EXPORT_SYMBOL_GPL(slic_transport_enable);

static LIST_HEAD(slic_devices);
static DEFINE_MUTEX(slic_devices_lock);
static BLOCKING_NOTIFIER_HEAD(slic_notifier);

int slic_register_device(struct slic_device *slic)
{
	if (!slic || !slic->dev || !slic->fxs_ops)
		return -EINVAL;

	INIT_LIST_HEAD(&slic->list);

	mutex_lock(&slic_devices_lock);
	list_add_tail(&slic->list, &slic_devices);
	mutex_unlock(&slic_devices_lock);

	blocking_notifier_call_chain(&slic_notifier,
				     SLIC_EVENT_DEVICE_ADD, slic);
	return 0;
}
EXPORT_SYMBOL_GPL(slic_register_device);

void slic_unregister_device(struct slic_device *slic)
{
	if (!slic)
		return;

	blocking_notifier_call_chain(&slic_notifier,
				     SLIC_EVENT_DEVICE_REMOVE, slic);

	mutex_lock(&slic_devices_lock);
	list_del_init(&slic->list);
	mutex_unlock(&slic_devices_lock);
}
EXPORT_SYMBOL_GPL(slic_unregister_device);

int slic_register_notifier(struct notifier_block *nb)
{
	struct slic_device *slic;
	int ret;

	ret = blocking_notifier_chain_register(&slic_notifier, nb);
	if (ret)
		return ret;

	mutex_lock(&slic_devices_lock);
	list_for_each_entry(slic, &slic_devices, list)
		nb->notifier_call(nb, SLIC_EVENT_DEVICE_ADD, slic);
	mutex_unlock(&slic_devices_lock);

	return 0;
}
EXPORT_SYMBOL_GPL(slic_register_notifier);

int slic_unregister_notifier(struct notifier_block *nb)
{
	return blocking_notifier_chain_unregister(&slic_notifier, nb);
}
EXPORT_SYMBOL_GPL(slic_unregister_notifier);

static const struct slic_pcm_ops *slic_pcm;
static void *slic_pcm_priv;
static DEFINE_MUTEX(slic_pcm_lock);

int slic_register_pcm(const struct slic_pcm_ops *ops, void *priv)
{
	int ret = 0;

	mutex_lock(&slic_pcm_lock);
	if (slic_pcm)
		ret = -EBUSY;
	else {
		slic_pcm = ops;
		slic_pcm_priv = priv;
	}
	mutex_unlock(&slic_pcm_lock);

	return ret;
}
EXPORT_SYMBOL_GPL(slic_register_pcm);

void slic_unregister_pcm(const struct slic_pcm_ops *ops)
{
	mutex_lock(&slic_pcm_lock);
	if (slic_pcm == ops) {
		slic_pcm = NULL;
		slic_pcm_priv = NULL;
	}
	mutex_unlock(&slic_pcm_lock);
}
EXPORT_SYMBOL_GPL(slic_unregister_pcm);

bool slic_pcm_ready(void)
{
	bool ready;

	mutex_lock(&slic_pcm_lock);
	ready = slic_pcm && (!slic_pcm->ready || slic_pcm->ready(slic_pcm_priv));
	mutex_unlock(&slic_pcm_lock);

	return ready;
}
EXPORT_SYMBOL_GPL(slic_pcm_ready);

MODULE_DESCRIPTION("Generic SLIC transport/device registry");
MODULE_LICENSE("GPL");
