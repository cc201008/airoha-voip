// SPDX-License-Identifier: GPL-2.0-only
/*
 * Airoha AN758x CSI transport.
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
#include <linux/string.h>

#include "an758x_csi.h"
#include "an758x_scu.h"
#include "slic.h"

#define AN758X_CSI_CFG		0x00
#define AN758X_CSI_TXRX		0x04
#define AN758X_CSI_CTL		0x08
#define AN758X_CSI_RX		0x0c

#define AN758X_CSI_CTL_READ	BIT(0)
#define AN758X_CSI_CTL_TX_ACK	BIT(1)
#define AN758X_CSI_CTL_RX_RDY	BIT(2)

/*
 * The OEM SPI_bytes_read() always transfers a full ten-byte CSI frame, with
 * the first byte carrying the interface latency and the payload starting at
 * byte 1.  The DXS parser only uses the bytes it needs, but the whole frame
 * must still be clocked out.  Reading fewer bytes leaves the remainder in
 * the wrapper and desynchronises the next transaction (on AN7583 the first
 * short read succeeds and every later one drifts to 0).
 */
#define AN758X_CSI_FRAME_LEN	10
/*
 * OEM spi_wraper_*_data() polls CTL with __const_udelay(0x218e) = 2 us,
 * and CSI_bytes_read()/write() leave __const_udelay(0xa7c6) = 10 us
 * between frame bytes.  The same constants are used by both TF and MF
 * vendor spi.ko builds.
 */
#define AN758X_CSI_WAIT_US	2
#define AN758X_CSI_GAP_US	10

#define AN758X_CSI_CFG_MASK	0xe0ffffefu
#define AN758X_CSI_CFG_VAL	0x0f000010u

#define AN758X_CSI_NP_SCU_IFACE_MODE	0x094
#define AN758X_CSI_NP_SCU_RESET		0x834
#define AN758X_CSI_NP_SCU_RESET_CSI	BIT(4)
#define AN758X_CSI_CHIP_SCU_CLKSRC	0x218
#define AN758X_CSI_CHIP_SCU_CLKSRC_MASK	0x002f3300u
#define AN758X_CSI_CHIP_SCU_CLKSRC_VAL	0x00001000u
#define AN758X_CSI_CHIP_SCU_PINMUX	0x1d0
#define AN758X_CSI_CHIP_SCU_PINMUX_MASK	0x00000c01u
#define AN758X_CSI_CHIP_SCU_PINMUX_VAL	0x00000c01u

struct an758x_csi {
	struct device *dev;
	void __iomem *base;
	struct mutex lock;
	struct slic_transport *transport;
	struct regmap *np_scu;
	struct regmap *chip_scu;
};

static int csi_wait(struct an758x_csi *csi, u32 bit)
{
	unsigned int i;

	/*
	 * OEM spi_wraper_*_data() reads the control register first and then
	 * delays before testing the ACK/RDY bit.  Keep the same order; a
	 * delay-first loop samples the previous transfer's state.
	 */
	for (i = 0; i < 20000; i++) {
		u32 ctl = readl(csi->base + AN758X_CSI_CTL);

		udelay(AN758X_CSI_WAIT_US);
		if (ctl & bit)
			return 0;
	}

	return -ETIMEDOUT;
}

/*
 * The OEM CSI_bytes_read()/CSI_bytes_write() rewrite CFG before every
 * transaction.  This arms the wrapper state machine; doing it only once
 * at probe time leaves the first transaction after a PCM/CSI reset with
 * an idle MISO line (reads back 0xff).
 */
static void csi_wrapper_config(struct an758x_csi *csi)
{
	u32 val;

	val = readl(csi->base + AN758X_CSI_CFG);
	writel((val & AN758X_CSI_CFG_MASK) | AN758X_CSI_CFG_VAL,
	       csi->base + AN758X_CSI_CFG);
}

static int csi_write_locked(struct an758x_csi *csi, u8 cmd0, u8 cmd1,
			    const void *buf, size_t len)
{
	const u8 *p = buf;
	size_t i;
	u32 ctl;
	int ret;

	csi_wrapper_config(csi);

	writel(cmd0, csi->base + AN758X_CSI_TXRX);
	ret = csi_wait(csi, AN758X_CSI_CTL_TX_ACK);
	if (ret)
		return ret;
	ctl = readl(csi->base + AN758X_CSI_CTL);
	writel(ctl | AN758X_CSI_CTL_TX_ACK, csi->base + AN758X_CSI_CTL);
	udelay(AN758X_CSI_GAP_US);

	writel(cmd1, csi->base + AN758X_CSI_TXRX);
	ret = csi_wait(csi, AN758X_CSI_CTL_TX_ACK);
	if (ret)
		return ret;
	ctl = readl(csi->base + AN758X_CSI_CTL);
	writel(ctl | AN758X_CSI_CTL_TX_ACK, csi->base + AN758X_CSI_CTL);
	udelay(AN758X_CSI_GAP_US);

	for (i = 0; i < len; i++) {
		writel(p[i], csi->base + AN758X_CSI_TXRX);
		ret = csi_wait(csi, AN758X_CSI_CTL_TX_ACK);
		if (ret)
			return ret;
		ctl = readl(csi->base + AN758X_CSI_CTL);
		writel(ctl | AN758X_CSI_CTL_TX_ACK, csi->base + AN758X_CSI_CTL);
		udelay(AN758X_CSI_GAP_US);
	}

	return 0;
}

static int csi_read_locked(struct an758x_csi *csi, u8 cmd0, u8 cmd1,
			   void *buf, size_t len, bool no_dummy)
{
	u8 frame[AN758X_CSI_FRAME_LEN];
	size_t i, off = no_dummy ? 0 : 1;
	u32 ctl;
	int ret;

	csi_wrapper_config(csi);

	writel(cmd0, csi->base + AN758X_CSI_TXRX);
	ret = csi_wait(csi, AN758X_CSI_CTL_TX_ACK);
	if (ret)
		return ret;
	ctl = readl(csi->base + AN758X_CSI_CTL);
	writel(ctl | AN758X_CSI_CTL_TX_ACK, csi->base + AN758X_CSI_CTL);
	udelay(AN758X_CSI_GAP_US);

	writel(cmd1, csi->base + AN758X_CSI_TXRX);
	ret = csi_wait(csi, AN758X_CSI_CTL_TX_ACK);
	if (ret)
		return ret;
	ctl = readl(csi->base + AN758X_CSI_CTL);
	writel(ctl | AN758X_CSI_CTL_TX_ACK, csi->base + AN758X_CSI_CTL);
	udelay(AN758X_CSI_GAP_US);

	/*
	 * Drain the complete ten-byte frame, exactly like OEM
	 * SPI_bytes_read(), then hand the requested payload bytes to the
	 * caller.  The first frame byte is the latency byte.
	 */
	for (i = 0; i < AN758X_CSI_FRAME_LEN; i++) {
		ctl = readl(csi->base + AN758X_CSI_CTL);
		writel(ctl | AN758X_CSI_CTL_READ, csi->base + AN758X_CSI_CTL);
		ret = csi_wait(csi, AN758X_CSI_CTL_RX_RDY);
		if (ret)
			return ret;
		frame[i] = readl(csi->base + AN758X_CSI_RX) & 0xff;
		ctl = readl(csi->base + AN758X_CSI_CTL);
		writel(ctl | AN758X_CSI_CTL_RX_RDY, csi->base + AN758X_CSI_CTL);
		udelay(AN758X_CSI_GAP_US);
	}

	if (len > AN758X_CSI_FRAME_LEN - off)
		len = AN758X_CSI_FRAME_LEN - off;
	memcpy(buf, frame + off, len);

	return 0;
}

int an758x_csi_write(struct an758x_csi *csi, u8 cmd0, u8 cmd1,
		     const void *buf, size_t len)
{
	unsigned long flags;
	int ret;

	if (!csi)
		return -ENODEV;

	mutex_lock(&csi->lock);
	/*
	 * OEM dxs_spi_read()/dxs_spi_write() run the whole ten-byte frame
	 * with interrupts disabled under a spinlock.  The wrapper keeps
	 * handshaking with the SLIC for the duration of the frame; letting
	 * an interrupt preempt it leaves the shared PCM/ZSI bus occupied
	 * and audibly glitches the audio.
	 */
	local_irq_save(flags);
	ret = csi_write_locked(csi, cmd0, cmd1, buf, len);
	local_irq_restore(flags);
	mutex_unlock(&csi->lock);

	return ret;
}
EXPORT_SYMBOL_GPL(an758x_csi_write);

static int an758x_csi_read_ex(struct an758x_csi *csi, u8 cmd0, u8 cmd1,
			      void *buf, size_t len, bool no_dummy)
{
	unsigned long flags;
	int ret;

	if (!csi)
		return -ENODEV;

	mutex_lock(&csi->lock);
	local_irq_save(flags);
	ret = csi_read_locked(csi, cmd0, cmd1, buf, len, no_dummy);
	local_irq_restore(flags);
	mutex_unlock(&csi->lock);

	return ret;
}

int an758x_csi_read(struct an758x_csi *csi, u8 cmd0, u8 cmd1,
		    void *buf, size_t len)
{
	return an758x_csi_read_ex(csi, cmd0, cmd1, buf, len, false);
}
EXPORT_SYMBOL_GPL(an758x_csi_read);

int an758x_csi_enable(struct an758x_csi *csi)
{
	if (!csi)
		return -ENODEV;

	mutex_lock(&csi->lock);
	csi_wrapper_config(csi);
	mutex_unlock(&csi->lock);

	return 0;
}
EXPORT_SYMBOL_GPL(an758x_csi_enable);

/*
 * Re-run the AN758x CSI bring-up after the SLIC reset GPIO has been
 * pulsed.  On these boards PCM is already running when the SLIC driver
 * probes, so the CSI wrapper must be resynchronised to the live PCM
 * clock before the first DXS transfer.
 */
int an758x_csi_reset(struct an758x_csi *csi)
{
	int ret = 0;

	if (!csi)
		return -ENODEV;

	mutex_lock(&csi->lock);

	if (csi->chip_scu) {
		ret = regmap_update_bits(csi->chip_scu,
					 AN758X_CSI_CHIP_SCU_CLKSRC,
					 AN758X_CSI_CHIP_SCU_CLKSRC_MASK,
					 AN758X_CSI_CHIP_SCU_CLKSRC_VAL);
		if (!ret)
			ret = regmap_update_bits(csi->chip_scu,
						 AN758X_CSI_CHIP_SCU_PINMUX,
						 AN758X_CSI_CHIP_SCU_PINMUX_MASK,
						 AN758X_CSI_CHIP_SCU_PINMUX_VAL);
	}
	if (ret)
		goto out;

	if (csi->np_scu) {
		ret = regmap_update_bits(csi->np_scu,
					 AN758X_CSI_NP_SCU_IFACE_MODE, 0xf, 0x5);
		if (ret)
			goto out;

		/*
		 * Pulse only the CSI reset.  PCM is already running here;
		 * bits 0 and 17 are PCM block resets and would stop the bit
		 * clock this transport needs.
		 */
		ret = regmap_update_bits(csi->np_scu,
					 AN758X_CSI_NP_SCU_RESET,
					 AN758X_CSI_NP_SCU_RESET_CSI,
					 AN758X_CSI_NP_SCU_RESET_CSI);
		if (ret)
			goto out;
		msleep(5);
		ret = regmap_update_bits(csi->np_scu,
					 AN758X_CSI_NP_SCU_RESET,
					 AN758X_CSI_NP_SCU_RESET_CSI, 0);
		if (ret)
			goto out;
		msleep(5);
	}

	csi_wrapper_config(csi);
out:
	mutex_unlock(&csi->lock);
	return ret;
}
EXPORT_SYMBOL_GPL(an758x_csi_reset);

struct an758x_csi *an758x_csi_get(struct device *dev, const char *name)
{
	struct platform_device *pdev;
	struct an758x_csi *csi;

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
EXPORT_SYMBOL_GPL(an758x_csi_get);

void an758x_csi_put(struct an758x_csi *csi)
{
	if (csi)
		module_put(THIS_MODULE);
}
EXPORT_SYMBOL_GPL(an758x_csi_put);

static int an758x_csi_bus_read(void *priv, u32 addr, void *buf, size_t len)
{
	bool no_dummy = addr & BIT(31);

	return an758x_csi_read_ex(priv, 0xbe, addr & ~BIT(31), buf, len,
				  no_dummy);
}

static int an758x_csi_bus_write(void *priv, u32 addr, const void *buf,
				size_t len)
{
	return an758x_csi_write(priv, 0x7e, addr, buf, len);
}

static int an758x_csi_bus_enable(void *priv)
{
	return an758x_csi_reset(priv);
}

static const struct slic_transport_ops an758x_csi_transport_ops = {
	.read = an758x_csi_bus_read,
	.write = an758x_csi_bus_write,
	.enable = an758x_csi_bus_enable,
};

static int an758x_csi_probe(struct platform_device *pdev)
{
	struct an758x_csi *csi;
	struct regmap *np_scu, *chip_scu;
	int ret;

	csi = devm_kzalloc(&pdev->dev, sizeof(*csi), GFP_KERNEL);
	if (!csi)
		return -ENOMEM;

	csi->dev = &pdev->dev;
	mutex_init(&csi->lock);
	csi->base = devm_platform_ioremap_resource_byname(pdev, "csi");
	if (IS_ERR(csi->base))
		return PTR_ERR(csi->base);

	np_scu = syscon_regmap_lookup_by_phandle(pdev->dev.of_node, "airoha,scu");
	if (IS_ERR(np_scu))
		np_scu = NULL;
	chip_scu = syscon_regmap_lookup_by_phandle(pdev->dev.of_node,
						  "airoha,chip-scu");
	if (IS_ERR(chip_scu))
		chip_scu = NULL;
	csi->np_scu = np_scu;
	csi->chip_scu = chip_scu;

	if (chip_scu) {
		/*
		 * The CSI wrapper owns only its own clock bits.  Bit 20 of
		 * 0x218 is the PCM clock (the ZSI driver learned the same:
		 * keep it out of the mask or the two interfaces reset each
		 * other).  The broad vendor table value is for single-driver
		 * bring-up, not for a PCM+CSI system.
		 */
		ret = regmap_update_bits(chip_scu,
					 AN758X_CSI_CHIP_SCU_CLKSRC,
					 AN758X_CSI_CHIP_SCU_CLKSRC_MASK,
					 AN758X_CSI_CHIP_SCU_CLKSRC_VAL);
		if (ret)
			goto err_put;
		ret = regmap_update_bits(chip_scu,
					 AN758X_CSI_CHIP_SCU_PINMUX,
					 AN758X_CSI_CHIP_SCU_PINMUX_MASK,
					 AN758X_CSI_CHIP_SCU_PINMUX_VAL);
		if (ret)
			goto err_put;
	}

	if (np_scu) {
		ret = regmap_update_bits(np_scu, AN758X_CSI_NP_SCU_IFACE_MODE,
					 0xf, 0x5);
		if (ret)
			goto err_put;
	}

	ret = an758x_csi_enable(csi);
	if (ret)
		goto err_put;

	if (np_scu) {
		/*
		 * Reset only the CSI wrapper (bit 4).  Bits 0 and 17 are the
		 * PCM block resets; the vendor SPI_Reset pulses them because
		 * its SPI bring-up owns the whole voice subsystem, which is
		 * not true here.
		 */
		regmap_update_bits(np_scu, AN758X_CSI_NP_SCU_RESET,
				   AN758X_CSI_NP_SCU_RESET_CSI,
				   AN758X_CSI_NP_SCU_RESET_CSI);
		msleep(5);
		regmap_update_bits(np_scu, AN758X_CSI_NP_SCU_RESET,
				   AN758X_CSI_NP_SCU_RESET_CSI, 0);
		msleep(5);
	}

	ret = an758x_csi_enable(csi);
	if (ret)
		goto err_put;

	platform_set_drvdata(pdev, csi);

	csi->transport = slic_register_transport(pdev->dev.of_node,
						 &an758x_csi_transport_ops,
						 csi, THIS_MODULE);
	if (IS_ERR(csi->transport)) {
		ret = PTR_ERR(csi->transport);
		goto err_put;
	}

	return 0;

err_put:
	return ret;
}

static void an758x_csi_remove(struct platform_device *pdev)
{
	struct an758x_csi *csi = platform_get_drvdata(pdev);

	if (!csi)
		return;

	slic_unregister_transport(csi->transport);
}

static const struct of_device_id an758x_csi_of_match[] = {
	{ .compatible = "airoha,an758x-csi" },
	{ }
};
MODULE_DEVICE_TABLE(of, an758x_csi_of_match);

static struct platform_driver an758x_csi_driver = {
	.probe = an758x_csi_probe,
	.remove = an758x_csi_remove,
	.driver = {
		.name = "an758x-csi",
		.of_match_table = an758x_csi_of_match,
	},
};
module_platform_driver(an758x_csi_driver);

MODULE_DESCRIPTION("Airoha AN758x CSI transport");
MODULE_LICENSE("GPL");
