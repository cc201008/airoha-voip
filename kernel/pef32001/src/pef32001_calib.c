// SPDX-License-Identifier: GPL-2.0-only
#include <linux/delay.h>
#include <linux/kernel.h>
#include <linux/module.h>

#include "pef32001.h"

static bool calibrate = true;
module_param(calibrate, bool, 0644);
MODULE_PARM_DESC(calibrate, "run the DUSLIC line calibration after BBD download");

/*
 * OEM dxs_alm_Calibration_Start() switches the channel to CALIBRATE and waits
 * for the SDD opmode notification.  The firmware keeps running the calibration
 * and then reports a second opmode change back to DISCONNECT; only after that
 * event does it accept the following ACTIVE request.  Sending ACTIVE on the
 * CALIBRATE notification makes the firmware drop the command and the line
 * stays in DISCONNECT (no battery feed).
 */
int pef_calibrate(struct slic_chip *slic)
{
	u32 msg[PEF_MBX_MAX_BYTES / 4];
	size_t nwords;
	int i, j, ret;

	if (!calibrate)
		return 0;

	slic->calib_done = false;
	slic->calib_pending = false;

	ret = pef_opmode_set(slic, DXS_OPMODE_DISCONNECT);
	if (ret)
		return ret;

	/* Drain the disconnect-mode transition event before calibrating. */
	msleep(50);
	for (j = 0; j < 64; j++) {
		ret = pef_mbx_read(slic, msg, ARRAY_SIZE(msg), &nwords);
		if (ret == -EAGAIN || !nwords)
			break;
		if (ret)
			break;
		pef_scan_outbox(slic, msg, nwords, NULL, 0);
	}
	slic->calib_done = false;
	slic->calib_pending = false;

	ret = pef_opmode_set(slic, DXS_OPMODE_CALIBRATE);
	if (ret)
		return ret;

	/* The completion event arrives roughly 130 ms after CALIBRATE. */
	for (i = 0; i < 100; i++) {
		for (j = 0; j < 64; j++) {
			ret = pef_mbx_read(slic, msg, ARRAY_SIZE(msg), &nwords);
			if (ret == -EAGAIN || !nwords)
				break;
			if (ret)
				break;
			pef_scan_outbox(slic, msg, nwords, NULL, 0);
		}
		if (slic->calib_done)
			break;
		msleep(20);
	}

	if (slic->calib_done)
		dev_info(slic->dev, "PEF32001 calibration complete\n");
	else
		dev_warn(slic->dev, "PEF32001 calibration timed out\n");

	return pef_opmode_set(slic, DXS_OPMODE_ACTIVE);
}
