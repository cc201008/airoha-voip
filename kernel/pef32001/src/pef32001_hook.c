// SPDX-License-Identifier: GPL-2.0-only
#include <linux/err.h>
#include <linux/jiffies.h>
#include <linux/kernel.h>
#include <linux/kthread.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/sched.h>
#include <linux/workqueue.h>

#include "pef32001.h"

unsigned int pef_hook_tick_ms = PEF_HOOK_TICK_MS;
module_param_named(hook_tick_ms, pef_hook_tick_ms, uint, 0664);
MODULE_PARM_DESC(hook_tick_ms, "Outbox poll interval in ms (default 10)");

/* OEM DXS_DTMF_encode_fw2ascii(): firmware tone code to ASCII digit. */
static u8 pef_dtmf_ascii(u8 fw)
{
	if (fw < 10)
		return '0' + fw;
	if (fw == 10)
		return '*';
	if (fw == 11)
		return '#';
	if (fw >= 12 && fw <= 15)
		return 'A' + (fw - 12);
	return 'X';
}

/*
 * OEM DXS_outbox_handler() only toggles DXS_DTMF_REC_CTRL from the event
 * handler, and its command layer is asynchronous.  Issuing the CSI command
 * inline re-enters the outbox scan (pef_cmd_write -> pef_drain_outbox),
 * which can turn a stray 0x24 reply into a hook event.  Defer it.
 */
void pef_dtmf_work(struct work_struct *work)
{
	struct slic_chip *slic = container_of(work, struct slic_chip, dtmf_work);
	bool on;

	mutex_lock(&slic->lock);
	on = slic->dtmf_want;
	if (on != slic->dtmf_on) {
		if (pef_dtmf_enable(slic, on)) {
			dev_warn(slic->dev, "PEF32001 DTMF %s failed\n",
				 on ? "enable" : "disable");
		} else {
			slic->dtmf_on = on;
		}
	}
	mutex_unlock(&slic->lock);
}

void pef_handle_event(struct slic_chip *slic, const u32 *msg, size_t nwords)
{
	bool offhook;
	u8 type = (msg[0] >> 24) & 0x1f;
	u8 sub = (msg[0] >> 8) & 0xff;
	u8 evt;

	if (nwords < 1 || type != 9)
		return;

	/*
	 * System/command error event (0x0900e2xx).  The firmware halts
	 * command processing until the host acknowledges with 0x0600e000.
	 */
	if (sub == 0xe2) {
		u32 ack = 0x0600e000;

		dev_warn(slic->dev,
			 "PEF32001 command error event %08x; ACK\n", msg[0]);
		pef_cmd_write(slic, ack, NULL, 0);
		return;
	}

	/* Short events carry the event code in byte 1. */
	evt = (msg[0] >> 8) & 0x1f;

	if (sub == 0xe0) {
		if (evt == 0)
			dev_info(slic->dev, "PEF32001 device ready event\n");
		return;
	}

	/*
	 * DTMF/CID messages use subcode 0x25.  The digit event is subcode
	 * byte 1 with the DTMF code in the next byte; the on-wire dword is
	 * byte-reversed relative to the native buffer, matching the 0x24
	 * path.
	 */
	if (sub == 0x25) {
		u8 evt25 = (nwords > 1) ? (msg[1] & 0x1f) : 0;

		if (evt25 == 1 && nwords > 1) {
			u8 fw = (msg[1] >> 8) & 0x0f;
			struct fxs_event event = {
				.type = FXS_EV_DTMF,
				.value = pef_dtmf_ascii(fw),
			};

			if (slic->hook_data)
				fxs_event_push(slic->hook_data, &event);
			dev_dbg(slic->dev, "PEF32001 DTMF '%c'\n",
				(char)event.value);
		}
		return;
	}

	if (sub != 0x24)
		return;

	/* SDD event code is the low byte of the header dword. */
	evt = msg[0] & 0x1f;
	if (nwords >= 2) {
		/* Long SDD events carry the event code in the second dword. */
		evt = msg[1] & 0x1f;
	}
	if (evt == 5) {
		u8 opmode = (nwords > 1) ? ((msg[1] >> 8) & 0xff) : 0xff;

		/*
		 * Event 5 reports an opmode change.  CALIBRATE is only an
		 * acknowledgement that calibration started; the firmware then
		 * returns to DISCONNECT when it has finished.
		 */
		if (opmode == DXS_OPMODE_CALIBRATE) {
			slic->calib_pending = true;
		} else if (opmode == DXS_OPMODE_DISCONNECT &&
			   slic->calib_pending) {
			slic->calib_pending = false;
			slic->calib_done = true;
		}
		return;
	}
	if (evt == 0 || evt == 3)
		return;
	if (evt != 9 && evt != 10)
		return;

	/*
	 * The firmware already debounces and reports each hook transition
	 * once: event 9 on-hook, event 10 off-hook.  Act on the first one.
	 */
	offhook = evt == 10;
	if (offhook == slic->hook_offhook)
		return;

	slic->hook_offhook = offhook;
	slic->hook_changed = true;
	if (offhook && slic->ringing) {
		slic->ringing = false;
		slic->ring_on = false;
		cancel_delayed_work(&slic->ring_work);
		pef_opmode_set(slic, DXS_OPMODE_ACTIVE);
	}
	/* OEM enables the DTMF/CID receiver on off-hook and stops it on-hook. */
	slic->dtmf_want = offhook;
	schedule_work(&slic->dtmf_work);
	wake_up_interruptible(&slic->hook_wait);
	if (slic->hook_cb)
		slic->hook_cb(slic->hook_data, offhook);
	dev_dbg(slic->dev, "PEF32001 hook event: %s\n",
		offhook ? "offhook" : "onhook");
}

/*
 * Walk a DXS outbox read.  The firmware can pack several messages into one
 * mailbox read; each message is a four-byte header followed by the payload
 * whose length is encoded in the header low byte.  Handle every event and
 * return whether the wanted reply was found.
 */
void pef_service(struct slic_chip *slic)
{
	u32 msg[PEF_MBX_MAX_BYTES / 4];
	size_t nwords;
	int ret;

	if (!READ_ONCE(slic->pef_ready))
		return;

	mutex_lock(&slic->lock);
	ret = pef_irq_service(slic, msg, ARRAY_SIZE(msg), &nwords);
	if (!ret && nwords)
		pef_scan_outbox(slic, msg, nwords, NULL, 0);
	mutex_unlock(&slic->lock);
}

static unsigned int pef_poll_interval_ms(void)
{
	unsigned int tick = READ_ONCE(pef_hook_tick_ms);

	if (tick < 1)
		tick = 1;
	return tick;
}

/*
 * Vendor mode-2 polling: a periodic TAPI timer marks the device pending
 * and wakes the dedicated DXS interrupt thread.  The thread performs one
 * status read per tick; CSI accesses stay IRQ-atomic in an758x-csi.
 */
static void pef_poll_timer_fn(struct timer_list *t)
{
	struct slic_chip *slic = timer_container_of(slic, t, pef_poll_timer);

	if (!READ_ONCE(slic->pef_ready) || READ_ONCE(slic->irq_driven))
		return;

	WRITE_ONCE(slic->pef_poll_pending, true);
	wake_up_interruptible(&slic->pef_poll_wait);
	mod_timer(&slic->pef_poll_timer,
		  jiffies + msecs_to_jiffies(pef_poll_interval_ms()));
}

static int pef_poll_thread_fn(void *data)
{
	struct slic_chip *slic = data;

	while (!kthread_should_stop()) {
		if (wait_event_interruptible(slic->pef_poll_wait,
				READ_ONCE(slic->pef_poll_pending) ||
				kthread_should_stop()))
			continue;
		if (kthread_should_stop())
			break;

		WRITE_ONCE(slic->pef_poll_pending, false);
		pef_service(slic);
	}
	return 0;
}

int pef_poll_start(struct slic_chip *slic)
{
	if (slic->pef_poll_thread)
		return 0;

	init_waitqueue_head(&slic->pef_poll_wait);
	WRITE_ONCE(slic->pef_poll_pending, false);
	timer_setup(&slic->pef_poll_timer, pef_poll_timer_fn, 0);

	slic->pef_poll_thread = kthread_run(pef_poll_thread_fn, slic,
					    "pef32001-poll");
	if (IS_ERR(slic->pef_poll_thread)) {
		int ret = PTR_ERR(slic->pef_poll_thread);

		slic->pef_poll_thread = NULL;
		return ret;
	}

	sched_set_fifo(slic->pef_poll_thread);
	mod_timer(&slic->pef_poll_timer,
		  jiffies + msecs_to_jiffies(pef_poll_interval_ms()));
	return 0;
}

void pef_poll_stop(struct slic_chip *slic)
{
	if (!slic->pef_poll_thread)
		return;

	timer_delete_sync(&slic->pef_poll_timer);
	wake_up_interruptible(&slic->pef_poll_wait);
	kthread_stop(slic->pef_poll_thread);
	slic->pef_poll_thread = NULL;
}

void pef_hook_cb(void *data, bool offhook)
{
	struct fxs_event event = {
		.type = FXS_EV_HOOK,
		.value = offhook,
	};

	fxs_event_push(data, &event);
}

int pef_get_hook(struct fxs_line *line, bool *offhook)
{
	struct slic_chip *slic = fxs_line_get_slic_priv(line);

	if (!slic)
		return -ENODEV;

	mutex_lock(&slic->lock);
	*offhook = slic->hook_offhook;
	mutex_unlock(&slic->lock);
	return 0;
}
