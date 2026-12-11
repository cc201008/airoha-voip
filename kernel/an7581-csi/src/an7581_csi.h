/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _AN7581_CSI_H
#define _AN7581_CSI_H

#include <linux/device.h>
#include <linux/types.h>

struct an7581_csi;

struct an7581_csi *an7581_csi_get(struct device *dev, const char *name);
void an7581_csi_put(struct an7581_csi *csi);

int an7581_csi_enable(struct an7581_csi *csi);
int an7581_csi_reset(struct an7581_csi *csi);
int an7581_csi_write(struct an7581_csi *csi, u8 cmd0, u8 cmd1,
		     const void *buf, size_t len);
int an7581_csi_read(struct an7581_csi *csi, u8 cmd0, u8 cmd1,
		    void *buf, size_t len);

#endif /* _AN7581_CSI_H */
