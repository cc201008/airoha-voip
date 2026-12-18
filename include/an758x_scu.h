/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _AN758X_SCU_H
#define _AN758X_SCU_H

#include <linux/bitops.h>
#include <linux/regmap.h>
#include <linux/types.h>

/*
 * AN758x PCM/SPI clock-source and pinmux setup, recovered from the vendor
 * pcm1.ko/spi.ko tables.  HIR 0xa/0xc use 0x214 for the clock-source
 * register; HIR 0xe/0xf/0x10 use 0x218.
 *
 * The vendor fxs3.ko gpio_clocksrc_init() uses interface type 3 (CSI),
 * which selects 0x00001000 for a single SLIC device and 0x00003000 when
 * more than one device is present.  The Nokia boards have one PEF32001.
 *
 * The pinmux register needs bit 0 (interface clock enable) and bits 10/11
 * (CSI mode): pcm1.ko writes 0x00000c01 and fxs3.ko then ORs 0xc00.
 */
#define AN758X_SCU_CLKSRC_MASK		0x003f3300u
#define AN758X_SCU_CLKSRC_VAL		0x00003000u
#define AN758X_SCU_CLKSRC_VAL_SINGLE	0x00001000u
#define AN758X_SCU_PINMUX_REG	0x1d0
#define AN758X_SCU_PINMUX_MASK	0x00000c01u
#define AN758X_SCU_PINMUX_VAL	0x00000c01u
#define AN758X_SCU_GATE_REG	0x1c4
#define AN758X_SCU_GATE_BIT	BIT(16)

static inline u32 an758x_scu_clksrc_reg(u32 hir)
{
	switch (hir) {
	case 0xa:
	case 0xc:
		return 0x214;
	case 0xe:
	case 0xf:
	case 0x10:
		return 0x218;
	default:
		return 0;
	}
}

static inline int an758x_scu_enable_val(struct regmap *chip_scu, u32 hir,
					u32 val)
{
	u32 clksrc = an758x_scu_clksrc_reg(hir);
	int ret;

	if (!chip_scu || !clksrc)
		return -EINVAL;

	ret = regmap_update_bits(chip_scu, clksrc,
				 AN758X_SCU_CLKSRC_MASK, val);
	if (ret)
		return ret;

	ret = regmap_update_bits(chip_scu, AN758X_SCU_PINMUX_REG,
				 AN758X_SCU_PINMUX_MASK,
				 AN758X_SCU_PINMUX_VAL);
	if (ret)
		return ret;

	return regmap_update_bits(chip_scu, AN758X_SCU_GATE_REG,
				  AN758X_SCU_GATE_BIT,
				  AN758X_SCU_GATE_BIT);
}

static inline int an758x_scu_enable(struct regmap *chip_scu, u32 hir)
{
	/* All current Nokia/HG5582A boards have a single SLIC device. */
	return an758x_scu_enable_val(chip_scu, hir,
				     AN758X_SCU_CLKSRC_VAL_SINGLE);
}

static inline int an758x_scu_enable_csi(struct regmap *chip_scu, u32 hir)
{
	return an758x_scu_enable_val(chip_scu, hir,
				     AN758X_SCU_CLKSRC_VAL_SINGLE);
}

#endif /* _AN758X_SCU_H */
