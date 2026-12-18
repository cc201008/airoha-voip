/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _AN758X_ZSI_H
#define _AN758X_ZSI_H

#include <linux/device.h>
#include <linux/types.h>

struct an758x_zsi;

int an758x_zsi_write(struct an758x_zsi *zsi, const u8 *buf, size_t len);
int an758x_zsi_read_reg(struct an758x_zsi *zsi, u8 ec, u8 reg,
			u8 *buf, size_t len);
int an758x_zsi_write_reg(struct an758x_zsi *zsi, u8 ec, u8 reg,
			 const u8 *buf, size_t len);
struct an758x_zsi *an758x_zsi_get(struct device *dev, const char *phandle);
void an758x_zsi_put(struct an758x_zsi *zsi);

#endif
