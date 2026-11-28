// SPDX-License-Identifier: GPL-2.0-only
#include <linux/delay.h>
#include <linux/kernel.h>
#include <linux/module.h>

#include "pef32001.h"

static bool calibrate = true;
module_param(calibrate, bool, 0644);
MODULE_PARM_DESC(calibrate, "run the DUSLIC line calibration after BBD download");

int pef_calibrate(struct slic_chip *slic)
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

