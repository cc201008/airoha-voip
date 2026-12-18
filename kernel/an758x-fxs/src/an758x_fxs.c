// SPDX-License-Identifier: GPL-2.0-only
/*
 * AN758x FXS provider for fxs-core.
 *
 * This module only binds the AN758x PCM engine to whatever SLIC device
 * slic-core has registered.  It does not know the board or the chip family.
 */

#include <linux/init.h>
#include <linux/fs.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/poll.h>

#include "fxs.h"
#include "an758x_pcm.h"
#include "slic.h"

static int an758x_pcm_open(struct fxs_line *line, struct file *file)
{
	return an758x_pcm_fxs_open(file);
}

static void an758x_pcm_close(struct fxs_line *line, struct file *file)
{
	an758x_pcm_fxs_close(file);
}

static ssize_t an758x_pcm_read(struct fxs_line *line, struct file *file,
			       char __user *buf, size_t count, loff_t *ppos)
{
	return an758x_pcm_fxs_read(file, buf, count, ppos);
}

static ssize_t an758x_pcm_write(struct fxs_line *line, struct file *file,
				const char __user *buf, size_t count,
				loff_t *ppos)
{
	return an758x_pcm_fxs_write(file, buf, count, ppos);
}

static __poll_t an758x_pcm_poll(struct fxs_line *line, struct file *file,
				poll_table *wait)
{
	return an758x_pcm_fxs_poll(file, wait);
}

static int an758x_pcm_set_echo_cancel(struct fxs_line *line, bool on)
{
	return an758x_pcm_fxs_set_echo_cancel(on);
}

static const struct fxs_pcm_ops an758x_pcm_ops = {
	.open		= an758x_pcm_open,
	.close		= an758x_pcm_close,
	.read		= an758x_pcm_read,
	.write		= an758x_pcm_write,
	.poll		= an758x_pcm_poll,
	.set_echo_cancel = an758x_pcm_set_echo_cancel,
};

static char *line_name = "line1";
module_param(line_name, charp, 0444);
MODULE_PARM_DESC(line_name, "FXS line name exposed through fxs-core");

static struct fxs_line *an758x_line;
static struct slic_device *an758x_slic;

static int an758x_attach(struct slic_device *slic)
{
	if (an758x_line)
		return 0;

	if (!slic_pcm_ready() || !an758x_pcm_fxs_ready())
		return -EPROBE_DEFER;

	an758x_line = fxs_register_line(NULL, line_name, THIS_MODULE,
					slic->fxs_ops, slic->fxs_priv,
					&an758x_pcm_ops, NULL);
	if (IS_ERR(an758x_line)) {
		int ret = PTR_ERR(an758x_line);

		an758x_line = NULL;
		return ret;
	}

	an758x_slic = slic;
	pr_info("an758x-fxs: %s line registered\n", line_name);
	return 0;
}

static void an758x_detach(struct slic_device *slic)
{
	if (an758x_slic != slic)
		return;

	fxs_unregister_line(an758x_line);
	an758x_line = NULL;
	an758x_slic = NULL;
}

static int an758x_fxs_notify(struct notifier_block *nb, unsigned long event,
			     void *data)
{
	struct slic_device *slic = data;
	int ret;

	switch (event) {
	case SLIC_EVENT_DEVICE_ADD:
		ret = an758x_attach(slic);
		if (ret == -EPROBE_DEFER)
			pr_warn("an758x-fxs: PCM not ready for %s\n",
				dev_name(slic->dev));
		else if (ret)
			pr_err("an758x-fxs: attach failed: %d\n", ret);
		break;
	case SLIC_EVENT_DEVICE_REMOVE:
		an758x_detach(slic);
		break;
	}

	return NOTIFY_OK;
}

static struct notifier_block an758x_fxs_nb = {
	.notifier_call = an758x_fxs_notify,
};

static int __init an758x_fxs_init(void)
{
	int ret;

	if (!an758x_pcm_fxs_ready())
		return -ENODEV;

	ret = slic_register_notifier(&an758x_fxs_nb);
	if (ret) {
		pr_err("an758x-fxs: notifier registration failed: %d\n", ret);
		return ret;
	}

	return 0;
}

static void __exit an758x_fxs_exit(void)
{
	slic_unregister_notifier(&an758x_fxs_nb);
	if (an758x_line) {
		fxs_unregister_line(an758x_line);
		an758x_line = NULL;
		an758x_slic = NULL;
	}
}

module_init(an758x_fxs_init);
module_exit(an758x_fxs_exit);

MODULE_INFO(author, "ming");
MODULE_INFO(description, "AN758x FXS line provider");
MODULE_LICENSE("GPL");
