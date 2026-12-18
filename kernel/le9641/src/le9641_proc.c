// SPDX-License-Identifier: GPL-2.0-only
#include <linux/fs.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/proc_fs.h>
#include <linux/string.h>
#include <linux/uaccess.h>

#include "le9641.h"

struct slic_chip *le9641_dbg;

static void slic_dump(struct slic_chip *slic)
{
	u8 devmode = 0, state = 0, opfunc = 0, tx = 0, rx = 0;
	u8 sig[VP886_SIGREG_LEN] = { 0 };

	slic_transport_read(slic->transport, (VP886_EC_1 << 8) | VP886_R_DEVMODE_RD,
				    &devmode, 1);
	slic_transport_read(slic->transport, (VP886_EC_1 << 8) | VP886_R_STATE_RD,
				    &state, 1);
	slic_transport_read(slic->transport, (VP886_EC_1 << 8) | VP886_R_OPFUNC_RD,
				    &opfunc, 1);
	slic_transport_read(slic->transport, (VP886_EC_1 << 8) | VP886_R_TXSLOT_RD,
				    &tx, 1);
	slic_transport_read(slic->transport, (VP886_EC_1 << 8) | VP886_R_RXSLOT_RD,
				    &rx, 1);
	slic_transport_read(slic->transport, VP886_R_SIGREG_RD, sig, sizeof(sig));

	dev_info(slic->dev,
		 "slic id=%02x/%02x devmode=%02x state=%02x opfunc=%02x tx=%u rx=%u sig=%*ph\n",
		 slic->rcn, slic->pcn, devmode, state, opfunc, tx, rx,
		 VP886_SIGREG_LEN, sig);
}

static ssize_t slic_proc_write(struct file *file, const char __user *ubuf,
			       size_t count, loff_t *ppos)
{
	struct slic_chip *slic = le9641_dbg;
	char *buf, *cmd;
	int ret = 0;

	if (!slic)
		return -ENODEV;

	buf = memdup_user_nul(ubuf, count);
	if (IS_ERR(buf))
		return PTR_ERR(buf);
	cmd = strim(buf);

	mutex_lock(&slic->lock);
	if (!strcmp(cmd, "detect")) {
		ret = le9641_detect(slic);
	} else if (!strcmp(cmd, "init")) {
		ret = slic_init(slic);
	} else if (!strcmp(cmd, "audio")) {
		ret = slic_audio_on(slic);
	} else if (!strcmp(cmd, "onhook")) {
		ret = slic_set_state(slic, VP886_SS_IDLE, false);
	} else if (!strcmp(cmd, "offhook")) {
		ret = slic_audio_on(slic);
	} else if (!strcmp(cmd, "ring")) {
		ret = slic_set_state(slic, VP886_SS_BAL_RING, false);
	} else if (!strcmp(cmd, "ringstop")) {
		ret = slic_set_state(slic, VP886_SS_IDLE, true);
	} else if (!strcmp(cmd, "hook")) {
		bool offhook;
		ret = slic_read_hook(slic, &offhook);
		if (!ret)
			dev_info(slic->dev, "hook=%s\n",
				 offhook ? "offhook" : "onhook");
	} else if (!strcmp(cmd, "dump")) {
		slic_dump(slic);
	} else {
		ret = -EINVAL;
	}
	mutex_unlock(&slic->lock);

	kfree(buf);
	return ret ? ret : count;
}

static ssize_t slic_proc_read(struct file *file, char __user *ubuf,
			      size_t count, loff_t *ppos)
{
	struct slic_chip *slic = le9641_dbg;
	char buf[128];
	u8 state = 0, opfunc = 0, tx = 0, rx = 0;
	u8 sig[VP886_SIGREG_LEN] = { 0 };
	bool offhook = false;
	int len;

	if (!slic)
		return -ENODEV;

	mutex_lock(&slic->lock);
	slic_transport_read(slic->transport, (VP886_EC_1 << 8) | VP886_R_STATE_RD,
				    &state, 1);
	slic_transport_read(slic->transport, (VP886_EC_1 << 8) | VP886_R_OPFUNC_RD,
				    &opfunc, 1);
	slic_transport_read(slic->transport, (VP886_EC_1 << 8) | VP886_R_TXSLOT_RD,
				    &tx, 1);
	slic_transport_read(slic->transport, (VP886_EC_1 << 8) | VP886_R_RXSLOT_RD,
				    &rx, 1);
	slic_transport_read(slic->transport, VP886_R_SIGREG_RD, sig, sizeof(sig));
	offhook = !!(sig[0] & VP886_SIGREG_HOOK);
	len = scnprintf(buf, sizeof(buf),
			"id=%02x/%02x state=%02x opfunc=%02x tx=%u rx=%u hook=%s\n",
			slic->rcn, slic->pcn, state, opfunc, tx, rx,
			offhook ? "offhook" : "onhook");
	mutex_unlock(&slic->lock);

	return simple_read_from_buffer(ubuf, count, ppos, buf, len);
}

const struct proc_ops slic_proc_ops = {
	.proc_read = slic_proc_read,
	.proc_write = slic_proc_write,
};

