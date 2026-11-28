// SPDX-License-Identifier: GPL-2.0-only
#include <linux/delay.h>
#include <linux/kernel.h>
#include <linux/module.h>

#include "le9641.h"

static const u8 dev_profile[] = {
	0x0d, 0xff, 0x00, 0x28, 0x04, 0x14,
	/* DEV_PROFILE_90V_IB_124, ZSI clock slot patched 0x40 -> 0x46 */
	0x46, 0x02, 0x44, 0x46, 0x5e, 0x0c, 0x80,
	0xf6, 0x66, 0x00, 0x64, 0x30, 0x74, 0x30,
	0xe4, 0x04, 0x92, 0x0a, 0xe6, 0x00,
	/* formatted parameters, not streamed */
	0x00, 0x03, 0x00, 0x00, 0x01, 0x65, 0x00, 0x64, 0x52,
	0x64, 0x52, 0xff, 0x66, 0x00, 0x5c, 0x5c, 0x04, 0x3c,
};

static const u8 dc_profile[] = {
	0x0d, 0x01, 0x00, 0x0c, 0x02, 0x03,
	0xc6, 0x92, 0x27,
	0x9c, 0x84, 0x58, 0x80, 0x02, 0x00, 0x07,
};

static const u8 ac_profile[] = {
	0xa4, 0x00, 0xf4, 0x4c, 0x01, 0x49,
	0xca, 0xf5, 0x98, 0xaa, 0x7b, 0xab,
	0x2c, 0xa3, 0x25, 0xa5, 0x24, 0xb2, 0x3d, 0x9a, 0x2a, 0xaa, 0xa6, 0x9f,
	0x01, 0x8a, 0x1d, 0x01, 0xa3, 0xa0, 0x2e, 0xb2, 0xb2, 0xba, 0xac, 0xa2,
	0xa6, 0xcb, 0x3b, 0x45, 0x88, 0x2a, 0x20, 0x3c, 0xbc, 0x4e, 0xa6, 0x2b,
	0xa5, 0x2b, 0x3e, 0xba, 0x8f, 0x82, 0xa8, 0x71, 0x80, 0xa9, 0xf0, 0x50,
	0x00, 0x86, 0x2a, 0x42, 0xa1, 0xcb, 0x1b, 0xa3, 0xa8, 0xfb, 0x87, 0xaa,
	0xfb, 0x9f, 0xa9, 0xf0, 0x96, 0x2e, 0x01,
	0x00,
};

static const u8 ring_profile[] = {
	0x0d, 0x04, 0x00, 0x12, 0x01, 0x0c,
	0xc0, 0x08, 0x00, 0x00, 0x00, 0x44, 0x3a, 0x9d, 0x00, 0x00, 0x00, 0x00,
	0xaa, 0x02, 0x0e, 0x00,
};

static int feed_ila = 0x07;
module_param(feed_ila, int, 0644);

int slic_set_feed(struct slic_chip *slic)
{
	const u8 *dc_mpi = dc_profile + VP_PROFILE_DATA_START;
	u8 dc[2] = { dc_mpi[1], (u8)((dc_mpi[2] & ~0x1f) | (feed_ila & 0x1f)) };
	u8 calctrl[3] = { 0, 0, 0 };
	int ret;

	ret = slic_cmd(slic, VP886_EC_1, VP886_R_DCFEED_WRT, dc, sizeof(dc));
	if (ret)
		return ret;

	/*
	 * The OEM VP-API init leaves the switcher in its low-power mode and
	 * clears CALCTRL.  Writing SWCTRL = 0x6f directly makes the Le9641
	 * ignore the state command and stay in shutdown on this board.
	 */
	ret = slic_cmd1(slic, VP886_EC_1, VP886_R_SWCTRL_WRT,
			VP886_SWCTRL_LP);
	if (ret)
		return ret;
	return slic_cmd(slic, VP886_EC_1, VP886_R_CALCTRL_WRT,
			calctrl, sizeof(calctrl));
}

int slic_init(struct slic_chip *slic)
{
	u8 devmode;
	int ret;

	if (slic->type == SLIC_CHIP_UNKNOWN) {
		ret = le9641_detect(slic);
		if (ret)
			return ret;
	}

	ret = slic_stream(slic, 0, "dev", dev_profile);
	if (ret)
		return ret;
	ret = slic_stream(slic, 0, "dc", dc_profile);
	if (ret)
		return ret;
	ret = slic_stream(slic, 0, "ac", ac_profile);
	if (ret)
		return ret;
	ret = slic_stream(slic, 0, "ring", ring_profile);
	if (ret)
		return ret;

	/* channel 1 needs its own DC/AC/ring copy */
	ret = slic_stream(slic, VP886_EC_1, "dc-ch", dc_profile);
	if (ret)
		return ret;
	ret = slic_stream(slic, VP886_EC_1, "ac-ch", ac_profile);
	if (ret)
		return ret;
	ret = slic_stream(slic, VP886_EC_1, "ring-ch", ring_profile);
	if (ret)
		return ret;

	ret = slic_transport_read(slic->transport,
				  (VP886_EC_1 << 8) | VP886_R_DEVMODE_RD,
				  &devmode, 1);
	if (ret)
		return ret;
	dev_info(slic->dev, "device profile loaded, devmode=%02x\n", devmode);

	ret = slic_audio_on(slic);
	if (ret)
		return ret;
	slic->initialised = true;
	dev_info(slic->dev, "audio up: bus slot %u, tx slot %u, linear 16-bit\n",
		 slic->bus_slot,
		 slic->tx_shift ? (slic->bus_slot ? slic->bus_slot - 1
						 : LE9642_MAX_SLOT)
				: slic->bus_slot);
	return 0;
}

