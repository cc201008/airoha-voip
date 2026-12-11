// SPDX-License-Identifier: GPL-2.0-only
#include <linux/delay.h>
#include <linux/gpio/consumer.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/workqueue.h>

#include "pef32001.h"

static unsigned int reset_interval_ms = 10;
module_param(reset_interval_ms, uint, 0644);
MODULE_PARM_DESC(reset_interval_ms, "PEF32001 reset pulse length in milliseconds");

static int pef_hw_init(struct slic_chip *slic)
{
	int ret;

	if (slic->pef_reset) {
		/*
		 * Match the OEM SPI_Reset(3) LED sequence: high, low, high.
		 * The GPIO is ACTIVE_LOW, so logical 0 is the released
		 * (high) level and logical 1 is the asserted (low) level.
		 * GPIOD_OUT_HIGH already drives the line low at request
		 * time, so drive it high first to produce a real falling
		 * edge before the reset pulse.
		 */
		gpiod_set_value_cansleep(slic->pef_reset, 0);
		msleep(slic->pef_reset_ms);
		gpiod_set_value_cansleep(slic->pef_reset, 1);
		msleep(slic->pef_reset_ms);
		gpiod_set_value_cansleep(slic->pef_reset, 0);
		msleep(slic->pef_reset_ms);
	}

	/*
	 * PCM is running by the time the SLIC driver probes, so repeat the
	 * CSI wrapper bring-up here.  The OEM fxs3.ko does the same after
	 * releasing the SLIC reset; doing it only at CSI probe time leaves
	 * the wrapper unsynchronised and DXS reads return 0xffff.
	 */
	ret = slic_transport_enable(slic->transport);
	if (ret) {
		dev_err(slic->dev, "PEF32001 CSI enable failed: %d\n", ret);
		return ret;
	}

	ret = pef_dxs_spi_setup(slic);
	if (ret)
		return ret;

	ret = pef_read_fw_version(slic);
	if (ret)
		dev_warn(slic->dev, "PEF32001 FW version read failed: %d\n", ret);

	ret = pef_bbd_load(slic);
	if (ret)
		return ret;

	ret = pef_calibrate(slic);
	if (ret)
		dev_warn(slic->dev, "PEF32001 calibration failed: %d\n", ret);

	return 0;
}

static int pef_probe(struct slic_chip *slic)
{
	struct platform_device *pdev = to_platform_device(slic->dev);
	int ret;

	slic->pef_reset = devm_gpiod_get_optional(&pdev->dev, "reset",
						  GPIOD_OUT_HIGH);
	if (IS_ERR(slic->pef_reset))
		return PTR_ERR(slic->pef_reset);

	slic->pef_reset_ms = reset_interval_ms;
	of_property_read_u32(pdev->dev.of_node, "reset-interval-ms",
			     &slic->pef_reset_ms);
	if (slic->pef_reset_ms < 5)
		slic->pef_reset_ms = 5;
	if (slic->pef_reset_ms > 500)
		slic->pef_reset_ms = 500;

	ret = pef_hw_init(slic);
	if (ret)
		return ret;

	INIT_DELAYED_WORK(&slic->hook_work, pef_hook_work);
	INIT_DELAYED_WORK(&slic->ring_work, pef_ring_work);
	slic->pef_ready = true;
	dev_info(slic->dev, "PEF32001 ready on CSI1\n");
	return 0;
}

static void pef_remove(struct slic_chip *slic)
{
	slic->pef_ready = false;
	slic->ringing = false;
	slic->ring_on = false;
	cancel_delayed_work_sync(&slic->ring_work);
	cancel_delayed_work_sync(&slic->hook_work);
}

static int pef_init(struct fxs_line *line)
{
	struct slic_chip *slic = fxs_line_get_slic_priv(line);
	int ret;

	if (!slic)
		return -ENODEV;

	mutex_lock(&slic->lock);
	ret = pef_pcm_if_cfg(slic);
	if (ret)
		goto out;
	ret = pef_pcm_ch_cfg(slic);
	if (ret)
		goto out;
	ret = pef_opmode_set(slic, DXS_OPMODE_ACTIVE);
	if (ret)
		goto out;

	slic_ring_cadence_reset(slic);
	slic->hook_cb = pef_hook_cb;
	slic->hook_data = line;
	slic->hook_streak = 0;
	slic->ringing = false;
	slic->ring_on = false;
	slic->initialised = true;
	schedule_delayed_work(&slic->hook_work,
			      msecs_to_jiffies(PEF_HOOK_TICK_MS));
out:
	mutex_unlock(&slic->lock);
	return ret;
}

static void pef_exit(struct fxs_line *line)
{
	struct slic_chip *slic = fxs_line_get_slic_priv(line);

	if (!slic)
		return;

	mutex_lock(&slic->lock);
	slic->initialised = false;
	slic->ringing = false;
	slic->ring_on = false;
	if (slic->hook_data == line) {
		slic->hook_cb = NULL;
		slic->hook_data = NULL;
	}
	mutex_unlock(&slic->lock);

	cancel_delayed_work_sync(&slic->ring_work);

	mutex_lock(&slic->lock);
	pef_pcm_ch_disable(slic);
	pef_pcm_if_disable(slic);
	pef_opmode_set(slic, DXS_OPMODE_DISABLED);
	mutex_unlock(&slic->lock);
}

static const struct fxs_slic_ops pef_ops = {
	.caps		= FXS_CAP_RING | FXS_CAP_HOOK,
	.init		= pef_init,
	.exit		= pef_exit,
	.set_ring	= pef_set_ring,
	.set_active	= pef_set_active,
	.get_hook	= pef_get_hook,
	.set_ring_cadence = pef_set_ring_cadence,
};

const struct fxs_slic_ops *pef32001_ops(void)
{
	return &pef_ops;
}

int pef32001_probe(struct slic_chip *slic)
{
	return pef_probe(slic);
}

void pef32001_remove(struct slic_chip *slic)
{
	pef_remove(slic);
}
