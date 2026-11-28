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

static unsigned int ring_on_ms = 1000;
module_param(ring_on_ms, uint, 0644);
MODULE_PARM_DESC(ring_on_ms, "PEF32001 ring cadence on time in milliseconds");

static unsigned int ring_off_ms = 4000;
module_param(ring_off_ms, uint, 0644);
MODULE_PARM_DESC(ring_off_ms, "PEF32001 ring cadence off time in milliseconds");

static bool calibrate = true;
module_param(calibrate, bool, 0644);
MODULE_PARM_DESC(calibrate, "run the DUSLIC line calibration after BBD download");

void pef_handle_event(struct slic_chip *slic, const u32 *msg,
			     size_t nwords)
{
	bool offhook;
	u8 evt;

	if (nwords < 2 || !pef_is_event(msg[0]))
		return;

	evt = msg[1] & 0x1f;
	if (evt == 0 || evt == 3 || evt == 5) {
		slic->calib_done = true;
		dev_info(slic->dev, "PEF32001 calibration event %u\n", evt);
		return;
	}
	if (evt != 9 && evt != 10)
		return;

	offhook = evt == 10;
	if (offhook == slic->hook_offhook) {
		slic->hook_streak = 0;
		return;
	}
	if (++slic->hook_streak < PEF_HOOK_DEBOUNCE)
		return;

	slic->hook_streak = 0;
	slic->hook_offhook = offhook;
	slic->hook_changed = true;
	if (offhook && slic->ringing) {
		slic->ringing = false;
		slic->ring_on = false;
		cancel_delayed_work(&slic->ring_work);
		pef_opmode_set(slic, DXS_OPMODE_ACTIVE);
	}
	wake_up_interruptible(&slic->hook_wait);
	if (slic->hook_cb)
		slic->hook_cb(slic->hook_data, offhook);
	dev_info(slic->dev, "PEF32001 hook event: %s\n",
		 offhook ? "offhook" : "onhook");
}

/*
 * Walk a DXS outbox read.  The firmware can pack several messages into one
 * mailbox read; each message is a four-byte header followed by the payload
 * whose length is encoded in the header low byte.  Handle every event and
 * return whether the wanted reply was found.
 */
static int pef_pcm_if_cfg(struct slic_chip *slic)
{
	u32 hdr = DXS_HDR(DXS_CMD_EOP, DXS_MOD_PCM, DXS_CHAN_A,
			  DXS_PCM_IF_CTRL_ECMD, DXS_PCM_IF_CTRL_LEN);
	u32 payload;

	/* EN=1, DSEN=1, XOFF=0, DBL=0, XS=rising, RS=rising,
	 * DRV0=full period, SHIFT=none, ROFF=0.
	 */
	payload = BIT(31) | BIT(30) | BIT(21);

	return pef_cmd_write(slic, hdr, &payload, 1);
}

static int pef_pcm_ch_cfg(struct slic_chip *slic)
{
	u32 hdr = DXS_HDR(DXS_CMD_EOP, DXS_MOD_PCM, DXS_CHAN_A,
			  DXS_PCM_CH_CTRL_ECMD, DXS_PCM_CH_CTRL_LEN);
	u32 payload;

	/* RTS=XTS=4, COD=16-bit linear, WIDE=8 kHz, EN=1. */
	payload = 4 | (4 << 8) | BIT(31);

	return pef_cmd_write(slic, hdr, &payload, 1);
}

static int pef_pcm_ch_disable(struct slic_chip *slic)
{
	u32 hdr = DXS_HDR(DXS_CMD_EOP, DXS_MOD_PCM, DXS_CHAN_A,
			  DXS_PCM_CH_CTRL_ECMD, DXS_PCM_CH_CTRL_LEN);
	u32 payload = 4 | (4 << 8);

	return pef_cmd_write(slic, hdr, &payload, 1);
}

static int pef_pcm_if_disable(struct slic_chip *slic)
{
	u32 hdr = DXS_HDR(DXS_CMD_EOP, DXS_MOD_PCM, DXS_CHAN_A,
			  DXS_PCM_IF_CTRL_ECMD, DXS_PCM_IF_CTRL_LEN);
	u32 payload = 0;

	return pef_cmd_write(slic, hdr, &payload, 1);
}

static void pef_hook_work(struct work_struct *work)
{
	struct slic_chip *slic = container_of(to_delayed_work(work),
						struct slic_chip,
						hook_work);
	u32 msg[PEF_MBX_MAX_BYTES / 4];
	size_t nwords;
	int ret;

	if (!slic->pef_ready)
		return;

	mutex_lock(&slic->lock);
	for (;;) {
		ret = pef_mbx_read(slic, msg, ARRAY_SIZE(msg), &nwords);
		if (ret == -EAGAIN)
			break;
		if (ret)
			break;
		if (!nwords)
			break;
		pef_scan_outbox(slic, msg, nwords, 0, NULL, 0);
	}
	mutex_unlock(&slic->lock);

	if (slic->pef_ready)
		schedule_delayed_work(&slic->hook_work,
				      msecs_to_jiffies(PEF_HOOK_TICK_MS));
}

static void pef_ring_work(struct work_struct *work)
{
	struct slic_chip *slic = container_of(to_delayed_work(work),
						struct slic_chip,
						ring_work);
	unsigned int delay_ms;
	bool on, restart;
	int ret;

	mutex_lock(&slic->lock);
	if (!slic->pef_ready || !slic->ringing) {
		mutex_unlock(&slic->lock);
		return;
	}

	on = !slic->ring_on;
	slic->ring_on = on;
	ret = pef_opmode_set(slic, on ? DXS_OPMODE_RING : DXS_OPMODE_DISABLED);
	if (ret)
		dev_warn(slic->dev, "PEF32001 ring %s failed: %d\n",
			 on ? "on" : "off", ret);

	restart = slic->ringing;
	mutex_unlock(&slic->lock);

	if (restart) {
		delay_ms = on ? slic->pef_ring_on_ms : slic->pef_ring_off_ms;
		delay_ms = clamp(delay_ms, 100U, 10000U);
		schedule_delayed_work(&slic->ring_work,
				      msecs_to_jiffies(delay_ms));
	}
}

static void pef_hook_cb(void *data, bool offhook)
{
	struct fxs_event event = {
		.type = FXS_EV_HOOK,
		.value = offhook,
	};

	fxs_event_push(data, &event);
}

static int pef_calibrate(struct slic_chip *slic)
{
	u32 msg[PEF_MBX_MAX_BYTES / 4];
	size_t nwords;
	int i, ret;

	if (!calibrate)
		return 0;

	slic->calib_done = false;

	ret = pef_opmode_set(slic, DXS_OPMODE_ACTIVE);
	if (ret)
		return ret;

	/* Drain the active-mode transition event before starting calibration. */
	msleep(50);
	for (;;) {
		ret = pef_mbx_read(slic, msg, ARRAY_SIZE(msg), &nwords);
		if (ret == -EAGAIN || !nwords)
			break;
		if (ret)
			break;
		pef_scan_outbox(slic, msg, nwords, 0, NULL, 0);
	}
	slic->calib_done = false;

	ret = pef_opmode_set(slic, DXS_OPMODE_CALIBRATE);
	if (ret)
		return ret;

	for (i = 0; i < 40; i++) {
		for (;;) {
			ret = pef_mbx_read(slic, msg, ARRAY_SIZE(msg), &nwords);
			if (ret == -EAGAIN || !nwords)
				break;
			if (ret)
				break;
			pef_scan_outbox(slic, msg, nwords, 0, NULL, 0);
		}
		if (slic->calib_done)
			break;
		msleep(50);
	}

	if (slic->calib_done)
		dev_info(slic->dev, "PEF32001 calibration complete\n");
	else
		dev_warn(slic->dev, "PEF32001 calibration timed out\n");

	return pef_opmode_set(slic, DXS_OPMODE_ACTIVE);
}

static int pef_hw_init(struct slic_chip *slic)
{
	int ret;

	if (slic->pef_reset) {
		gpiod_set_value_cansleep(slic->pef_reset, 0);
		msleep(slic->pef_reset_ms);
		gpiod_set_value_cansleep(slic->pef_reset, 1);
		msleep(slic->pef_reset_ms);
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

	slic->pef_ring_on_ms = ring_on_ms;
	slic->pef_ring_off_ms = ring_off_ms;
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

static int pef_set_ring(struct fxs_line *line, bool on)
{
	struct slic_chip *slic = fxs_line_get_slic_priv(line);
	bool start = false;
	int ret = 0;

	if (!slic || !slic->pef_ready)
		return -ENODEV;

	if (!on) {
		mutex_lock(&slic->lock);
		slic->ringing = false;
		slic->ring_on = false;
		mutex_unlock(&slic->lock);

		cancel_delayed_work(&slic->ring_work);

		mutex_lock(&slic->lock);
		ret = pef_opmode_set(slic, slic->hook_offhook ?
				     DXS_OPMODE_ACTIVE : DXS_OPMODE_STANDBY);
		mutex_unlock(&slic->lock);
		return ret;
	}

	mutex_lock(&slic->lock);
	if (!slic->ringing) {
		slic->ringing = true;
		slic->ring_on = false;
		slic->ring_tick = 0;
		start = true;
	}
	mutex_unlock(&slic->lock);

	if (start)
		schedule_delayed_work(&slic->ring_work, 0);

	return 0;
}

static int pef_set_active(struct fxs_line *line, bool on)
{
	struct slic_chip *slic = fxs_line_get_slic_priv(line);
	int ret;

	if (!slic || !slic->pef_ready)
		return -ENODEV;

	mutex_lock(&slic->lock);
	slic->ringing = false;
	slic->ring_on = false;
	ret = pef_opmode_set(slic, on ? DXS_OPMODE_ACTIVE : DXS_OPMODE_STANDBY);
	mutex_unlock(&slic->lock);

	cancel_delayed_work(&slic->ring_work);
	return ret;
}

static int pef_set_profile(struct fxs_line *line,
			   const struct fxs_profile *profile)
{
	struct slic_chip *slic = fxs_line_get_slic_priv(line);
	unsigned int on, off;

	if (!slic)
		return -ENODEV;

	on = profile->ring_cadence_ms;
	off = profile->reserved[0];
	if (!on)
		on = ring_on_ms;
	if (!off)
		off = ring_off_ms;

	on = clamp(on, 100U, 10000U);
	off = clamp(off, 100U, 10000U);

	mutex_lock(&slic->lock);
	slic->pef_ring_on_ms = on;
	slic->pef_ring_off_ms = off;
	mutex_unlock(&slic->lock);

	return 0;
}

static int pef_get_hook(struct fxs_line *line, bool *offhook)
{
	struct slic_chip *slic = fxs_line_get_slic_priv(line);

	if (!slic)
		return -ENODEV;

	mutex_lock(&slic->lock);
	*offhook = slic->hook_offhook;
	mutex_unlock(&slic->lock);
	return 0;
}

static const struct fxs_slic_ops pef_ops = {
	.caps		= FXS_CAP_RING | FXS_CAP_HOOK,
	.init		= pef_init,
	.exit		= pef_exit,
	.set_ring	= pef_set_ring,
	.set_active	= pef_set_active,
	.get_hook	= pef_get_hook,
	.set_profile	= pef_set_profile,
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

