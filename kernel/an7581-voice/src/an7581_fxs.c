// SPDX-License-Identifier: GPL-2.0-only
/*
 * AN7581 FXS provider for fxs-core.
 *
 * This module only binds the AN7581 PCM engine to whatever SLIC device
 * slic-core has registered.  It does not know the board or the chip family.
 */

#include <linux/init.h>
#include <linux/fs.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/poll.h>

#include "fxs.h"
#include "an7581_pcm.h"
#include "slic_core.h"

static int an7581_pcm_open(struct fxs_line *line, struct file *file)
{
	return an7581_pcm_fxs_open(file);
}

static void an7581_pcm_close(struct fxs_line *line, struct file *file)
{
	an7581_pcm_fxs_close(file);
}

static ssize_t an7581_pcm_read(struct fxs_line *line, struct file *file,
			       char __user *buf, size_t count, loff_t *ppos)
{
	return an7581_pcm_fxs_read(file, buf, count, ppos);
}

static ssize_t an7581_pcm_write(struct fxs_line *line, struct file *file,
				const char __user *buf, size_t count,
				loff_t *ppos)
{
	return an7581_pcm_fxs_write(file, buf, count, ppos);
}

static __poll_t an7581_pcm_poll(struct fxs_line *line, struct file *file,
				poll_table *wait)
{
	return an7581_pcm_fxs_poll(file, wait);
}

static int an7581_pcm_set_echo_cancel(struct fxs_line *line, bool on)
{
	return an7581_pcm_fxs_set_echo_cancel(on);
}

static const struct fxs_pcm_ops an7581_pcm_ops = {
	.open		= an7581_pcm_open,
	.close		= an7581_pcm_close,
	.read		= an7581_pcm_read,
	.write		= an7581_pcm_write,
	.poll		= an7581_pcm_poll,
	.set_echo_cancel = an7581_pcm_set_echo_cancel,
};

static char *line_name = "line1";
module_param(line_name, charp, 0444);
MODULE_PARM_DESC(line_name, "FXS line name exposed through fxs-core");

static struct fxs_line *an7581_line;
static struct slic_device *an7581_slic;

static int an7581_attach(struct slic_device *slic)
{
	if (an7581_line)
		return 0;

	if (!slic_pcm_ready() || !an7581_pcm_fxs_ready())
		return -EPROBE_DEFER;

	an7581_line = fxs_register_line(NULL, line_name, THIS_MODULE,
					slic->fxs_ops, slic->fxs_priv,
					&an7581_pcm_ops, NULL);
	if (IS_ERR(an7581_line)) {
		int ret = PTR_ERR(an7581_line);

		an7581_line = NULL;
		return ret;
	}

	an7581_slic = slic;
	pr_info("an7581-fxs: %s line registered\n", line_name);
	return 0;
}

static void an7581_detach(struct slic_device *slic)
{
	if (an7581_slic != slic)
		return;

	fxs_unregister_line(an7581_line);
	an7581_line = NULL;
	an7581_slic = NULL;
}

static int an7581_fxs_notify(struct notifier_block *nb, unsigned long event,
			     void *data)
{
	struct slic_device *slic = data;
	int ret;

	switch (event) {
	case SLIC_EVENT_DEVICE_ADD:
		ret = an7581_attach(slic);
		if (ret == -EPROBE_DEFER)
			pr_warn("an7581-fxs: PCM not ready for %s\n",
				dev_name(slic->dev));
		else if (ret)
			pr_err("an7581-fxs: attach failed: %d\n", ret);
		break;
	case SLIC_EVENT_DEVICE_REMOVE:
		an7581_detach(slic);
		break;
	}

	return NOTIFY_OK;
}

static struct notifier_block an7581_fxs_nb = {
	.notifier_call = an7581_fxs_notify,
};

static int __init an7581_fxs_init(void)
{
	int ret;

	if (!an7581_pcm_fxs_ready())
		return -ENODEV;

	ret = slic_register_notifier(&an7581_fxs_nb);
	if (ret) {
		pr_err("an7581-fxs: notifier registration failed: %d\n", ret);
		return ret;
	}

	return 0;
}

static void __exit an7581_fxs_exit(void)
{
	slic_unregister_notifier(&an7581_fxs_nb);
	if (an7581_line) {
		fxs_unregister_line(an7581_line);
		an7581_line = NULL;
		an7581_slic = NULL;
	}
}

module_init(an7581_fxs_init);
module_exit(an7581_fxs_exit);

MODULE_INFO(author, "ming");
MODULE_INFO(description, "AN7581 FXS line provider");
MODULE_LICENSE("GPL");
