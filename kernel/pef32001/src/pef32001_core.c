// SPDX-License-Identifier: GPL-2.0-only
#include <linux/delay.h>
#include <linux/gpio.h>
#include <linux/gpio/consumer.h>
#include <linux/mfd/syscon.h>
#include <linux/regmap.h>
#include <linux/interrupt.h>
#include <linux/of_gpio.h>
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

static int skip_reset;
module_param(skip_reset, int, 0644);
MODULE_PARM_DESC(skip_reset, "do not pulse the PEF reset GPIO (keep running firmware)");

static bool use_slic_irq = true;
module_param(use_slic_irq, bool, 0644);
MODULE_PARM_DESC(use_slic_irq,
		 "wake the outbox reader from the SLIC interrupt line");

/*
 * The PEF32001 INT output is an active-low level signal on a board GPIO.
 * The threaded IRQ performs the CSI transaction in process context and
 * only returns once the mailbox has been drained, so the level line is
 * deasserted before the GPIO controller unmasks it again.
 */
static irqreturn_t pef_gpio_irq_thread(int irq, void *data)
{
	struct slic_chip *slic = data;
	int i;

	if (!READ_ONCE(slic->pef_ready))
		return IRQ_HANDLED;

	for (i = 0; i < 8; i++) {
		pef_service(slic);
		if (slic->irq_gpio < 0 ||
		    gpio_get_value_cansleep(slic->irq_gpio))
			break;
	}

	return IRQ_HANDLED;
}

/*
 * Optional overrides for boards whose DT does not carry int-gpios or the
 * pull-up description.  The DT properties are authoritative when present.
 */
static int int_gpio = -1;
module_param(int_gpio, int, 0644);
MODULE_PARM_DESC(int_gpio, "global GPIO number of the SLIC INT line");

static int int_pull_bit = -1;
module_param(int_pull_bit, int, 0644);
MODULE_PARM_DESC(int_pull_bit, "pinctrl pull-up bit (chip SCU 0x4c) for the INT line");

static int pef_hw_init(struct slic_chip *slic)
{
	int ret;

	if (slic->pef_reset && !skip_reset) {
		/*
		 * Match the OEM SPI_Reset(3) sequence: assert, release,
		 * assert again, then configure the CSI wrapper while the
		 * SLIC is still held in reset and release it last.  The
		 * GPIO is ACTIVE_LOW, so logical 1 asserts the line.
		 */
		gpiod_set_value_cansleep(slic->pef_reset, 1);
		msleep(slic->pef_reset_ms);

		gpiod_set_value_cansleep(slic->pef_reset, 0);
		msleep(slic->pef_reset_ms);

		gpiod_set_value_cansleep(slic->pef_reset, 1);
		msleep(slic->pef_reset_ms);

		ret = slic_transport_enable(slic->transport);
		if (ret)
			return ret;

		gpiod_set_value_cansleep(slic->pef_reset, 0);
		msleep(slic->pef_reset_ms);
		{
			u16 binf = 0;

			pef_reg_read16(slic, DXS_HOST_BINF, &binf);
			dev_info(slic->dev,
				 "PEF32001 BINF after reset release: %04x\n",
				 binf);
		}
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

	/*
	 * OEM DXS_ResetController(0) runs before the download path:
	 * BCFG=0, HOST_CFG=0x84, then wait for the boot-info handshake.
	 */
	msleep(100);
	ret = pef_reg_write16(slic, DXS_HOST_BCFG, 0);
	if (ret)
		return ret;
	ret = pef_reg_write16(slic, DXS_HOST_CFG, 0x0084);
	if (ret)
		return ret;
	{
		unsigned int i;
		u16 binf = 0;

		for (i = 0; i < 500; i++) {
			ret = pef_reg_read16(slic, DXS_HOST_BINF, &binf);
			if (ret)
				return ret;
			if ((binf & 0xf0) && binf != 0xffff)
				break;
			msleep(2);
		}
	}

	/*
	 * OEM DXS_ChipAccessInit(): dxs_init_spi() followed by
	 * dxs_DefaultRegInit() before the firmware download starts.
	 */
	ret = pef_reg_write16(slic, DXS_HOST_IEN1, 0x0801);
	if (ret)
		return ret;
	ret = pef_reg_write16(slic, DXS_HOST_IEN2, 0x0300);
	if (ret)
		return ret;

	ret = pef_fw_download(slic);
	if (ret) {
		dev_err(slic->dev, "PEF32001 firmware download failed: %d\n",
			ret);
		return ret;
	}

	/* OEM DXS_FW_Start(): one version read after the 500 ms boot wait. */
	ret = pef_read_fw_version(slic);
	if (ret)
		dev_warn(slic->dev, "PEF32001 FW version read failed: %d\n",
			 ret);

	/*
	 * OEM DXS_FW_Start() finishes the boot handshake with CFG=6 once the
	 * application firmware is up.  The mailbox only accepts commands in
	 * this mode; CFG=0x84 is the download/SPI mode.
	 */
	ret = pef_reg_write16(slic, DXS_HOST_CFG, 0x0006);
	if (ret)
		return ret;

	ret = pef_fw_init(slic);
	if (ret)
		dev_warn(slic->dev, "PEF32001 FW init failed: %d\n", ret);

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

	slic->irq = -1;
	slic->irq_gpio = -1;
	slic->pef_reset = devm_gpiod_get_optional(&pdev->dev, "reset",
						  GPIOD_OUT_HIGH);
	if (IS_ERR(slic->pef_reset))
		return PTR_ERR(slic->pef_reset);

	slic->pef_reset_ms = reset_interval_ms;
	of_property_read_u32(pdev->dev.of_node, "reset-interval-ms",
			     &slic->pef_reset_ms);
	{
		u32 pull;

		if (!of_property_read_u32(pdev->dev.of_node,
					  "maxlinear,int-pull-bit", &pull))
			int_pull_bit = pull;
	}
	if (slic->pef_reset_ms < 5)
		slic->pef_reset_ms = 5;
	if (slic->pef_reset_ms > 500)
		slic->pef_reset_ms = 500;

	ret = pef_hw_init(slic);
	if (ret)
		return ret;

	INIT_DELAYED_WORK(&slic->ring_work, pef_ring_work);
	INIT_WORK(&slic->dtmf_work, pef_dtmf_work);
	slic->pef_ready = true;

	/*
	 * The SLIC INT line is a plain active-low GPIO: it stays low while
	 * an outbox message is pending and returns high once the mailbox has
	 * been read.  Use a falling-edge threaded IRQ so the CSI transaction
	 * runs in process context; the line is still low while the thread
	 * runs, so it cannot retrigger until the mailbox is drained.
	 */
	if (use_slic_irq) {
		int irq;

		slic->irq_gpio = of_get_named_gpio(pdev->dev.of_node,
						   "int-gpios", 0);
		if (slic->irq_gpio == -EPROBE_DEFER)
			return -EPROBE_DEFER;
		if (slic->irq_gpio < 0 && int_gpio >= 0)
			slic->irq_gpio = int_gpio;

		if (slic->irq_gpio >= 0) {
			ret = gpio_request_one(slic->irq_gpio, GPIOF_IN,
					       "pef32001-int");
			if (!ret && int_pull_bit >= 0) {
				struct regmap *scu;

				scu = syscon_regmap_lookup_by_compatible(
						"airoha,an7583-chip-scu");
				if (IS_ERR(scu))
					scu = syscon_regmap_lookup_by_compatible(
						"airoha,en7581-chip-scu");
				if (!IS_ERR(scu))
					regmap_update_bits(scu, 0x4c,
							   BIT(int_pull_bit),
							   BIT(int_pull_bit));
			}
			if (ret) {
				dev_warn(slic->dev,
					 "PEF32001 INT GPIO %d busy (%d)\n",
					 slic->irq_gpio, ret);
				slic->irq_gpio = -1;
			} else {
				irq = gpio_to_irq(slic->irq_gpio);
				if (irq < 0) {
					dev_warn(slic->dev,
						 "PEF32001 INT GPIO %d has no IRQ\n",
						 slic->irq_gpio);
				} else {
					ret = request_threaded_irq(irq, NULL,
							pef_gpio_irq_thread,
							IRQF_TRIGGER_FALLING |
							IRQF_ONESHOT,
							"pef32001", slic);
					if (ret) {
						dev_warn(slic->dev,
							 "PEF32001 INT IRQ %d failed (%d); polling\n",
							 irq, ret);
					} else {
						slic->irq = irq;
						slic->irq_driven = true;
						dev_info(slic->dev,
							 "PEF32001 events on INT GPIO %d IRQ %d\n",
							 slic->irq_gpio, irq);
					}
				}
			}
		}
	}

	if (!slic->irq_driven) {
		ret = pef_poll_start(slic);
		if (ret) {
			dev_err(slic->dev,
				"PEF32001 poll thread failed: %d\n", ret);
			return ret;
		}
		dev_info(slic->dev, "PEF32001 polling every %u ms\n",
			 pef_hook_tick_ms ?: 1);
	}

	dev_info(slic->dev, "PEF32001 ready on CSI1\n");
	return 0;
}

static void pef_remove(struct slic_chip *slic)
{
	slic->pef_ready = false;
	slic->irq_driven = false;
	if (slic->irq >= 0) {
		free_irq(slic->irq, slic);
		slic->irq = -1;
	}
	if (slic->irq_gpio >= 0) {
		gpio_free(slic->irq_gpio);
		slic->irq_gpio = -1;
	}
	pef_poll_stop(slic);
	slic->ringing = false;
	slic->ring_on = false;
	cancel_delayed_work_sync(&slic->ring_work);
	cancel_work_sync(&slic->dtmf_work);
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
	slic->ringing = false;
	slic->ring_on = false;
	slic->initialised = true;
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
	pef_opmode_set(slic, DXS_OPMODE_DISCONNECT);
	mutex_unlock(&slic->lock);
}

static const struct fxs_slic_ops pef_ops = {
	.caps		= FXS_CAP_RING | FXS_CAP_HOOK | FXS_CAP_DTMF_RX,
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
