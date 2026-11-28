// SPDX-License-Identifier: GPL-2.0-only
/*
 * MaxLinear PEF32001 platform glue.
 *
 * The chip protocol lives in pef32001_access.c, bbd.c and alm.c.  This file only matches the
 * SLIC device tree node, resolves the generic CSI transport and registers
 * the chip with slic-core.
 */

#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/slab.h>

#include "slic_chip.h"
#include "slic_core.h"
#include "pef32001.h"

static int pef32001_drv_probe(struct platform_device *pdev)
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

	np = of_parse_phandle(pdev->dev.of_node, "airoha,csi", 0);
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

	ret = pef32001_probe(slic);
	if (ret)
		goto err_transport;

	slic->slic.dev = &pdev->dev;
	slic->slic.transport = slic->transport;
	slic->slic.fxs_ops = pef32001_ops();
	slic->slic.fxs_priv = slic;

	platform_set_drvdata(pdev, slic);

	ret = slic_register_device(&slic->slic);
	if (ret)
		goto err_chip;

	return 0;

err_chip:
	pef32001_remove(slic);
err_transport:
	slic_put_transport(slic->transport);
	return ret;
}

static void pef32001_drv_remove(struct platform_device *pdev)
{
	struct slic_chip *slic = platform_get_drvdata(pdev);

	if (!slic)
		return;

	slic_unregister_device(&slic->slic);
	pef32001_remove(slic);
	slic_put_transport(slic->transport);
}

static const struct of_device_id pef32001_of_match[] = {
	{ .compatible = "maxlinear,pef32001" },
	{ }
};
MODULE_DEVICE_TABLE(of, pef32001_of_match);

static struct platform_driver pef32001_driver = {
	.probe = pef32001_drv_probe,
	.remove = pef32001_drv_remove,
	.driver = {
		.name = "pef32001",
		.of_match_table = pef32001_of_match,
	},
};
module_platform_driver(pef32001_driver);

MODULE_DESCRIPTION("MaxLinear PEF32001 SLIC driver");
MODULE_LICENSE("GPL");
