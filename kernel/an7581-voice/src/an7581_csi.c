// SPDX-License-Identifier: GPL-2.0-only
/*
 * Airoha AN7581 CSI transport.
 *
 * The CSI wrapper is the same PCM-SPI block used by ZSI.  CSI transfers
 * carry a two-byte command followed by a byte stream; this module owns the
 * wrapper handshake and exposes a small transport API so SLIC backends do
 * not duplicate the register access.
 */

#include <linux/delay.h>
#include <linux/io.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/slab.h>

#include "an7581_csi.h"

#define AN7581_CSI_CFG		0x00
#define AN7581_CSI_TXRX		0x04
#define AN7581_CSI_CTL		0x08
#define AN7581_CSI_RX		0x0c
#define AN7581_CSI_EN		0x10

#define AN7581_CSI_CTL_READ	BIT(0)
#define AN7581_CSI_CTL_TX_ACK	BIT(1)
#define AN7581_CSI_CTL_RX_RDY	BIT(2)

#define AN7581_CSI_CFG_MASK	0xe0ffffefu
#define AN7581_CSI_CFG_VAL	0x0f000010u
#define AN7581_CSI_EN_VAL	0x19

struct an7581_csi {
	struct device *dev;
	void __iomem *base;
	struct mutex lock;
};

static unsigned int gap_us = 1000;
module_param(gap_us, uint, 0644);
MODULE_PARM_DESC(gap_us, "delay between CSI wrapper bytes in microseconds");

static int csi_wait(struct an7581_csi *csi, u32 bit)
{
	unsigned int i;

	for (i = 0; i < 20000; i++) {
		if (readl(csi->base + AN7581_CSI_CTL) & bit)
			return 0;
		udelay(1);
	}

	return -ETIMEDOUT;
}

static int csi_write_locked(struct an7581_csi *csi, u8 cmd0, u8 cmd1,
			    const void *buf, size_t len)
{
	const u8 *p = buf;
	size_t i;
	u32 ctl;
	int ret;

	writel(cmd0, csi->base + AN7581_CSI_TXRX);
	ret = csi_wait(csi, AN7581_CSI_CTL_TX_ACK);
	if (ret)
		return ret;
	ctl = readl(csi->base + AN7581_CSI_CTL);
	writel(ctl | AN7581_CSI_CTL_TX_ACK, csi->base + AN7581_CSI_CTL);
	usleep_range(gap_us, gap_us + 100);

	writel(cmd1, csi->base + AN7581_CSI_TXRX);
	ret = csi_wait(csi, AN7581_CSI_CTL_TX_ACK);
	if (ret)
		return ret;
	ctl = readl(csi->base + AN7581_CSI_CTL);
	writel(ctl | AN7581_CSI_CTL_TX_ACK, csi->base + AN7581_CSI_CTL);
	usleep_range(gap_us, gap_us + 100);

	for (i = 0; i < len; i++) {
		writel(p[i], csi->base + AN7581_CSI_TXRX);
		ret = csi_wait(csi, AN7581_CSI_CTL_TX_ACK);
		if (ret)
			return ret;
		ctl = readl(csi->base + AN7581_CSI_CTL);
		writel(ctl | AN7581_CSI_CTL_TX_ACK, csi->base + AN7581_CSI_CTL);
		usleep_range(gap_us, gap_us + 100);
	}

	return 0;
}

static int csi_read_locked(struct an7581_csi *csi, u8 cmd0, u8 cmd1,
			   void *buf, size_t len)
{
	u8 *p = buf;
	size_t i;
	u32 ctl;
	int ret;

	writel(cmd0, csi->base + AN7581_CSI_TXRX);
	ret = csi_wait(csi, AN7581_CSI_CTL_TX_ACK);
	if (ret)
		return ret;
	ctl = readl(csi->base + AN7581_CSI_CTL);
	writel(ctl | AN7581_CSI_CTL_TX_ACK, csi->base + AN7581_CSI_CTL);
	usleep_range(gap_us, gap_us + 100);

	writel(cmd1, csi->base + AN7581_CSI_TXRX);
	ret = csi_wait(csi, AN7581_CSI_CTL_TX_ACK);
	if (ret)
		return ret;
	ctl = readl(csi->base + AN7581_CSI_CTL);
	writel(ctl | AN7581_CSI_CTL_TX_ACK, csi->base + AN7581_CSI_CTL);
	usleep_range(gap_us, gap_us + 100);

	for (i = 0; i < len; i++) {
		ctl = readl(csi->base + AN7581_CSI_CTL);
		writel(ctl | AN7581_CSI_CTL_READ, csi->base + AN7581_CSI_CTL);
		ret = csi_wait(csi, AN7581_CSI_CTL_RX_RDY);
		if (ret)
			return ret;
		p[i] = readl(csi->base + AN7581_CSI_RX) & 0xff;
		ctl = readl(csi->base + AN7581_CSI_CTL);
		writel(ctl | AN7581_CSI_CTL_RX_RDY, csi->base + AN7581_CSI_CTL);
		usleep_range(gap_us, gap_us + 100);
	}

	return 0;
}

int an7581_csi_write(struct an7581_csi *csi, u8 cmd0, u8 cmd1,
		     const void *buf, size_t len)
{
	int ret;

	if (!csi)
		return -ENODEV;

	mutex_lock(&csi->lock);
	ret = csi_write_locked(csi, cmd0, cmd1, buf, len);
	mutex_unlock(&csi->lock);

	return ret;
}
EXPORT_SYMBOL_GPL(an7581_csi_write);

int an7581_csi_read(struct an7581_csi *csi, u8 cmd0, u8 cmd1,
		    void *buf, size_t len)
{
	int ret;

	if (!csi)
		return -ENODEV;

	mutex_lock(&csi->lock);
	ret = csi_read_locked(csi, cmd0, cmd1, buf, len);
	mutex_unlock(&csi->lock);

	return ret;
}
EXPORT_SYMBOL_GPL(an7581_csi_read);

int an7581_csi_enable(struct an7581_csi *csi)
{
	u32 val;

	if (!csi)
		return -ENODEV;

	mutex_lock(&csi->lock);
	val = readl(csi->base + AN7581_CSI_CFG);
	writel((val & AN7581_CSI_CFG_MASK) | AN7581_CSI_CFG_VAL,
	       csi->base + AN7581_CSI_CFG);
	writel(readl(csi->base + AN7581_CSI_EN) | AN7581_CSI_EN_VAL,
	       csi->base + AN7581_CSI_EN);
	mutex_unlock(&csi->lock);

	return 0;
}
EXPORT_SYMBOL_GPL(an7581_csi_enable);

struct an7581_csi *an7581_csi_get(struct device *dev, const char *name)
{
	struct platform_device *pdev;
	struct an7581_csi *csi;

	if (!dev || !name)
		return ERR_PTR(-EINVAL);

	pdev = to_platform_device(dev);
	csi = devm_kzalloc(dev, sizeof(*csi), GFP_KERNEL);
	if (!csi)
		return ERR_PTR(-ENOMEM);

	csi->dev = dev;
	mutex_init(&csi->lock);
	csi->base = devm_platform_ioremap_resource_byname(pdev, name);
	if (IS_ERR(csi->base))
		return ERR_CAST(csi->base);

	if (!try_module_get(THIS_MODULE))
		return ERR_PTR(-ENODEV);

	return csi;
}
EXPORT_SYMBOL_GPL(an7581_csi_get);

void an7581_csi_put(struct an7581_csi *csi)
{
	if (csi)
		module_put(THIS_MODULE);
}
EXPORT_SYMBOL_GPL(an7581_csi_put);

MODULE_DESCRIPTION("Airoha AN7581 CSI transport");
MODULE_LICENSE("GPL");
