// SPDX-License-Identifier: GPL-2.0-only
/*
 * Zarlink Le9641/Le9642 platform glue.
 *
 * The VP886 protocol lives in le9641_regs.c, profile.c, hook.c and ring.c.  This file only matches the
 * SLIC device tree node, resolves the generic ZSI transport and registers
 * the chip with slic-core.
 */

#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/slab.h>

#include "slic_chip.h"
#include "slic_core.h"
#include "le9641.h"

static int le9641_drv_probe(struct platform_device *pdev)
{
	struct slic_chip *slic;
	struct device_node *np;
	u32 slots;
	int ret;

	slic = devm_kzalloc(&pdev->dev, sizeof(*slic), GFP_KERNEL);
	if (!slic)
		return -ENOMEM;

	slic->dev = &pdev->dev;
	mutex_init(&slic->lock);
	init_waitqueue_head(&slic->hook_wait);

	slic->bus_slot = 4;
	if (!of_property_read_u32_array(pdev->dev.of_node, "airoha,bus-slots",
					&slots, 1))
		slic->bus_slot = slots;

	slic->tx_shift = true;
	if (of_property_read_bool(pdev->dev.of_node, "airoha,no-zsi-tx-shift"))
		slic->tx_shift = false;

	np = of_parse_phandle(pdev->dev.of_node, "airoha,zsi", 0);
	if (!np)
		return -EINVAL;

	slic->transport = slic_get_transport(np);
	of_node_put(np);
	if (!slic->transport)
		return -EPROBE_DEFER;

	if (!slic_pcm_ready()) {
		ret = -EPROBE_DEFER;
		goto err_transport;
	}

	ret = le9641_detect(slic);
	if (ret)
		goto err_transport;

	ret = le9641_probe(slic);
	if (ret)
		goto err_transport;

	slic->slic.dev = &pdev->dev;
	slic->slic.transport = slic->transport;
	slic->slic.fxs_ops = le9641_ops();
	slic->slic.fxs_priv = slic;

	platform_set_drvdata(pdev, slic);

	ret = slic_register_device(&slic->slic);
	if (ret)
		goto err_chip;

	return 0;

err_chip:
	le9641_remove(slic);
err_transport:
	slic_put_transport(slic->transport);
	return ret;
}

static void le9641_drv_remove(struct platform_device *pdev)
{
	struct slic_chip *slic = platform_get_drvdata(pdev);

	if (!slic)
		return;

	slic_unregister_device(&slic->slic);
	le9641_remove(slic);
	slic_put_transport(slic->transport);
}

static const struct of_device_id le9641_of_match[] = {
	{ .compatible = "microsemi,le9641" },
	{ }
};
MODULE_DEVICE_TABLE(of, le9641_of_match);

static struct platform_driver le9641_driver = {
	.probe = le9641_drv_probe,
	.remove = le9641_drv_remove,
	.driver = {
		.name = "le9641",
		.of_match_table = le9641_of_match,
	},
};
module_platform_driver(le9641_driver);

MODULE_DESCRIPTION("Zarlink Le9641/Le9642 SLIC driver");
MODULE_LICENSE("GPL");
