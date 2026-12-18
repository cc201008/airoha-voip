/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _AN758X_CSI_H
#define _AN758X_CSI_H

#include <linux/device.h>
#include <linux/types.h>

struct an758x_csi;

struct an758x_csi *an758x_csi_get(struct device *dev, const char *name);
void an758x_csi_put(struct an758x_csi *csi);

int an758x_csi_enable(struct an758x_csi *csi);
int an758x_csi_reset(struct an758x_csi *csi);
int an758x_csi_write(struct an758x_csi *csi, u8 cmd0, u8 cmd1,
		     const void *buf, size_t len);
int an758x_csi_read(struct an758x_csi *csi, u8 cmd0, u8 cmd1,
		    void *buf, size_t len);

#endif /* _AN758X_CSI_H */
