// SPDX-License-Identifier: GPL-2.0-only
/*
 * AN7581 FXS provider for fxs-core.
 *
 * The PCM engine and the SLIC backend keep their register-level code; this
 * file binds the PCM engine and whichever SLIC backend detects the hardware
 * to one generic FXS line.
 */

#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/init.h>
#include <linux/fs.h>
#include <linux/kmod.h>
#include <linux/of.h>
#include <linux/poll.h>

#include "fxs.h"

#include "an7581_pcm.h"

/* The two SLIC backends are alternative modules.  Resolve whichever one
 * was loaded at runtime so the FXS provider has no hard dependency on both.
 */
extern const struct fxs_slic_ops *an7581_slic_le9641_get_ops(void **priv);
extern void an7581_slic_le9641_put(void);
extern const struct fxs_slic_ops *an7581_slic_pef32001_get_ops(void **priv);
extern void an7581_slic_pef32001_put(void);

typedef const struct fxs_slic_ops *(*an7581_get_ops_fn)(void **priv);
typedef void (*an7581_put_ops_fn)(void);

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

static const char *an7581_slic_module_name(void)
{
	struct device_node *np;

	np = of_find_compatible_node(NULL, NULL, "maxlinear,pef32001");
	if (np) {
		of_node_put(np);
		return "an7581-slic-pef32001";
	}

	np = of_find_compatible_node(NULL, NULL, "fiberhome,hg5582a-le9641");
	if (!np)
		np = of_find_compatible_node(NULL, NULL, "microsemi,le9641");
	if (np) {
		of_node_put(np);
		return "an7581-slic-le9641";
	}

	return NULL;
}

static struct fxs_line *an7581_line;
static an7581_get_ops_fn an7581_get_ops;
static an7581_put_ops_fn an7581_put_ops;
static void *an7581_get_sym;
static void *an7581_put_sym;

static int __init an7581_fxs_init(void)
{
	const struct fxs_slic_ops *slic_ops;
	const char *slic_module;
	void *slic_priv = NULL;
	const char *backend;
	bool got_ops = false;
	int ret;

	if (!an7581_pcm_fxs_ready())
		return -ENODEV;

	/*
	 * The SLIC backend is an alternative module selected by the board
	 * device tree.  Ask modprobe for it here so that an7581-fxs remains
	 * the only modules.d entry and brings up its own SLIC dependency.
	 */
	slic_module = an7581_slic_module_name();
	if (slic_module) {
		ret = request_module(slic_module);
		if (ret)
			pr_warn("an7581-fxs: request_module(%s) failed: %d\n",
				slic_module, ret);
	}

	an7581_get_sym = symbol_get(an7581_slic_pef32001_get_ops);
	if (an7581_get_sym) {
		an7581_get_ops = (an7581_get_ops_fn)an7581_get_sym;
		an7581_put_sym = symbol_get(an7581_slic_pef32001_put);
		an7581_put_ops = (an7581_put_ops_fn)an7581_put_sym;
		backend = "PEF32001";
	} else {
		an7581_get_sym = symbol_get(an7581_slic_le9641_get_ops);
		if (an7581_get_sym) {
			an7581_get_ops = (an7581_get_ops_fn)an7581_get_sym;
			an7581_put_sym = symbol_get(an7581_slic_le9641_put);
			an7581_put_ops = (an7581_put_ops_fn)an7581_put_sym;
			backend = "Le9641";
		}
	}

	if (!an7581_get_ops) {
		pr_err("an7581-fxs: no SLIC module loaded\n");
		return -ENODEV;
	}

	slic_ops = an7581_get_ops(&slic_priv);
	if (IS_ERR(slic_ops)) {
		pr_err("an7581-fxs: no SLIC ops\n");
		ret = PTR_ERR(slic_ops);
		goto err_put;
	}
	got_ops = true;

	an7581_line = fxs_register_line(NULL, line_name, THIS_MODULE,
					slic_ops, slic_priv,
					&an7581_pcm_ops, NULL);
	if (IS_ERR(an7581_line)) {
		ret = PTR_ERR(an7581_line);
		goto err_put;
	}

	pr_info("an7581-fxs: %s line (%s backend)\n", line_name, backend);
	return 0;

err_put:
	if (got_ops && an7581_put_ops)
		an7581_put_ops();
	if (an7581_put_sym)
		symbol_put_addr(an7581_put_sym);
	if (an7581_get_sym)
		symbol_put_addr(an7581_get_sym);
	return ret;
}

static void __exit an7581_fxs_exit(void)
{
	fxs_unregister_line(an7581_line);
	an7581_line = NULL;
	if (an7581_put_ops)
		an7581_put_ops();
	if (an7581_put_sym)
		symbol_put_addr(an7581_put_sym);
	if (an7581_get_sym)
		symbol_put_addr(an7581_get_sym);
}

module_init(an7581_fxs_init);
module_exit(an7581_fxs_exit);

MODULE_INFO(author, "ming");
MODULE_INFO(description, "AN7581 FXS line provider");
MODULE_LICENSE("GPL");
