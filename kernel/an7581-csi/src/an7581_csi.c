// SPDX-License-Identifier: GPL-2.0-only
/*
 * Airoha AN7581 CSI transport.
 *
 * The CSI wrapper is the same PCM-SPI block used by ZSI.  CSI transfers
 * carry a two-byte command followed by a byte stream; this module owns the
 * wrapper handshake and exposes a small transport API so SLIC backends do
 * not duplicate the register access.
 */

#include <linux/bitops.h>
#include <linux/delay.h>
#include <linux/io.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/mfd/syscon.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/regmap.h>
#include <linux/slab.h>

#include "an7581_csi.h"
#include "an758x_scu.h"
#include "slic.h"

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

#define AN7581_CSI_NP_SCU_IFACE_MODE	0x094
#define AN7581_CSI_NP_SCU_RESET		0x834
#define AN7581_CSI_NP_SCU_RESET_CSI	BIT(4)
#define AN7581_CSI_CHIP_SCU_CLKSRC	0x218
#define AN7581_CSI_CHIP_SCU_CLKSRC_MASK	0x002f3300u
#define AN7581_CSI_CHIP_SCU_CLKSRC_VAL	0x00001000u
#define AN7581_CSI_CHIP_SCU_PINMUX	0x1d0
#define AN7581_CSI_CHIP_SCU_PINMUX_MASK	0x00000c01u
#define AN7581_CSI_CHIP_SCU_PINMUX_VAL	0x00000c01u

struct an7581_csi {
	struct device *dev;
	void __iomem *base;
	struct mutex lock;
	struct slic_transport *transport;
	struct regmap *np_scu;
	struct regmap *chip_scu;
	bool scu_hir_valid;
	u32 scu_hir;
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

/*
 * The OEM CSI_bytes_read()/CSI_bytes_write() rewrite CFG before every
 * transaction.  This arms the wrapper state machine; doing it only once
 * at probe time leaves the first transaction after a PCM/CSI reset with
 * an idle MISO line (reads back 0xff).
 */
static void csi_wrapper_config(struct an7581_csi *csi)
{
	u32 val;

	val = readl(csi->base + AN7581_CSI_CFG);
	writel((val & AN7581_CSI_CFG_MASK) | AN7581_CSI_CFG_VAL,
	       csi->base + AN7581_CSI_CFG);
	writel(readl(csi->base + AN7581_CSI_EN) | AN7581_CSI_EN_VAL,
	       csi->base + AN7581_CSI_EN);
}

static int csi_write_locked(struct an7581_csi *csi, u8 cmd0, u8 cmd1,
			    const void *buf, size_t len)
{
	const u8 *p = buf;
	size_t i;
	u32 ctl;
	int ret;

	csi_wrapper_config(csi);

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

	csi_wrapper_config(csi);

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
	if (!csi)
		return -ENODEV;

	mutex_lock(&csi->lock);
	csi_wrapper_config(csi);
	mutex_unlock(&csi->lock);

	return 0;
}
EXPORT_SYMBOL_GPL(an7581_csi_enable);

/*
 * Re-run the AN758x CSI bring-up after the SLIC reset GPIO has been
 * pulsed.  On these boards PCM is already running when the SLIC driver
 * probes, so the CSI wrapper must be resynchronised to the live PCM
 * clock before the first DXS transfer.
 */
int an7581_csi_reset(struct an7581_csi *csi)
{
	int ret = 0;

	if (!csi)
		return -ENODEV;

	mutex_lock(&csi->lock);

	if (csi->chip_scu) {
		if (csi->scu_hir_valid) {
			ret = an758x_scu_enable_csi(csi->chip_scu, csi->scu_hir);
		} else {
			ret = regmap_update_bits(csi->chip_scu,
						 AN7581_CSI_CHIP_SCU_CLKSRC,
						 AN7581_CSI_CHIP_SCU_CLKSRC_MASK,
						 AN7581_CSI_CHIP_SCU_CLKSRC_VAL);
			if (!ret)
				ret = regmap_update_bits(csi->chip_scu,
							 AN7581_CSI_CHIP_SCU_PINMUX,
							 AN7581_CSI_CHIP_SCU_PINMUX_MASK,
							 AN7581_CSI_CHIP_SCU_PINMUX_VAL);
		}
	}
	if (ret)
		goto out;

	if (csi->np_scu) {
		ret = regmap_update_bits(csi->np_scu,
					 AN7581_CSI_NP_SCU_IFACE_MODE, 0xf, 0x5);
		if (ret)
			goto out;

		/*
		 * Pulse only the CSI reset.  PCM is already running here;
		 * bits 0 and 17 are PCM block resets and would stop the bit
		 * clock this transport needs.
		 */
		ret = regmap_update_bits(csi->np_scu,
					 AN7581_CSI_NP_SCU_RESET,
					 AN7581_CSI_NP_SCU_RESET_CSI,
					 AN7581_CSI_NP_SCU_RESET_CSI);
		if (ret)
			goto out;
		msleep(5);
		ret = regmap_update_bits(csi->np_scu,
					 AN7581_CSI_NP_SCU_RESET,
					 AN7581_CSI_NP_SCU_RESET_CSI, 0);
		if (ret)
			goto out;
		msleep(5);
	}

	csi_wrapper_config(csi);
out:
	mutex_unlock(&csi->lock);
	return ret;
}
EXPORT_SYMBOL_GPL(an7581_csi_reset);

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

static int an7581_csi_bus_read(void *priv, u32 addr, void *buf, size_t len)
{
	return an7581_csi_read(priv, 0xbe, addr, buf, len);
}

static int an7581_csi_bus_write(void *priv, u32 addr, const void *buf,
				size_t len)
{
	return an7581_csi_write(priv, 0x7e, addr, buf, len);
}

static int an7581_csi_bus_enable(void *priv)
{
	return an7581_csi_reset(priv);
}

static const struct slic_transport_ops an7581_csi_transport_ops = {
	.read = an7581_csi_bus_read,
	.write = an7581_csi_bus_write,
	.enable = an7581_csi_bus_enable,
};

static int an7581_csi_probe(struct platform_device *pdev)
{
	struct an7581_csi *csi;
	struct regmap *np_scu, *chip_scu;
	int ret;

	csi = an7581_csi_get(&pdev->dev, "csi");
	if (IS_ERR(csi))
		return PTR_ERR(csi);

	np_scu = syscon_regmap_lookup_by_phandle(pdev->dev.of_node, "airoha,scu");
	if (IS_ERR(np_scu))
		np_scu = NULL;
	chip_scu = syscon_regmap_lookup_by_phandle(pdev->dev.of_node,
						  "airoha,chip-scu");
	if (IS_ERR(chip_scu))
		chip_scu = NULL;
	if (!of_property_read_u32(pdev->dev.of_node, "airoha,scu-hir",
				  &csi->scu_hir))
		csi->scu_hir_valid = true;

	csi->np_scu = np_scu;
	csi->chip_scu = chip_scu;

	if (chip_scu) {
		if (csi->scu_hir_valid) {
			ret = an758x_scu_enable_csi(chip_scu, csi->scu_hir);
			if (ret)
				goto err_put;
		} else {
			ret = regmap_update_bits(chip_scu,
						 AN7581_CSI_CHIP_SCU_CLKSRC,
						 AN7581_CSI_CHIP_SCU_CLKSRC_MASK,
						 AN7581_CSI_CHIP_SCU_CLKSRC_VAL);
			if (ret)
				goto err_put;
			ret = regmap_update_bits(chip_scu,
						 AN7581_CSI_CHIP_SCU_PINMUX,
						 AN7581_CSI_CHIP_SCU_PINMUX_MASK,
						 AN7581_CSI_CHIP_SCU_PINMUX_VAL);
			if (ret)
				goto err_put;
		}
	}

	if (np_scu) {
		ret = regmap_update_bits(np_scu, AN7581_CSI_NP_SCU_IFACE_MODE,
					 0xf, 0x5);
		if (ret)
			goto err_put;
	}

	ret = an7581_csi_enable(csi);
	if (ret)
		goto err_put;

	if (np_scu) {
		static const u32 reset_bits[] = { BIT(4), BIT(0), BIT(17) };
		unsigned int i, count = csi->scu_hir_valid ? ARRAY_SIZE(reset_bits) : 1;

		/*
		 * Vendor SPI_Reset pulses CSI reset (bit 4), PCM reset (bit 0)
		 * and the shared reset (bit 17) for AN758x CSI boards.
		 */
		for (i = 0; i < count; i++) {
			u32 bit = reset_bits[i];

			regmap_update_bits(np_scu, AN7581_CSI_NP_SCU_RESET,
					   bit, bit);
			msleep(5);
			regmap_update_bits(np_scu, AN7581_CSI_NP_SCU_RESET,
					   bit, 0);
			msleep(5);
		}
	}

	ret = an7581_csi_enable(csi);
	if (ret)
		goto err_put;

	platform_set_drvdata(pdev, csi);

	csi->transport = slic_register_transport(pdev->dev.of_node,
						 &an7581_csi_transport_ops,
						 csi, THIS_MODULE);
	if (IS_ERR(csi->transport)) {
		ret = PTR_ERR(csi->transport);
		goto err_put;
	}

	return 0;

err_put:
	an7581_csi_put(csi);
	return ret;
}

static void an7581_csi_remove(struct platform_device *pdev)
{
	struct an7581_csi *csi = platform_get_drvdata(pdev);

	if (!csi)
		return;

	slic_unregister_transport(csi->transport);
	an7581_csi_put(csi);
}

static const struct of_device_id an7581_csi_of_match[] = {
	{ .compatible = "airoha,an7581-csi" },
	{ .compatible = "airoha,an7583-csi" },
	{ }
};
MODULE_DEVICE_TABLE(of, an7581_csi_of_match);

static struct platform_driver an7581_csi_driver = {
	.probe = an7581_csi_probe,
	.remove = an7581_csi_remove,
	.driver = {
		.name = "an7581-csi",
		.of_match_table = an7581_csi_of_match,
	},
};
module_platform_driver(an7581_csi_driver);

MODULE_DESCRIPTION("Airoha AN7581 CSI transport");
MODULE_LICENSE("GPL");
