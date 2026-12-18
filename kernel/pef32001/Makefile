# SPDX-License-Identifier: GPL-2.0-only
include $(TOPDIR)/rules.mk
include $(INCLUDE_DIR)/kernel.mk

PKG_NAME:=pef32001
PKG_RELEASE:=1
PKG_LICENSE:=GPL-2.0-only

PKG_BUILD_DIR:=$(KERNEL_BUILD_DIR)/$(PKG_NAME)
PKG_BUILD_PARALLEL:=1

include $(INCLUDE_DIR)/package.mk

PKG_VERSION:=

define KernelPackage/pef32001
  SUBMENU:=Voice over IP
  TITLE:=MaxLinear PEF32001 DUSLIC-XS driver
  DEPENDS:=@(TARGET_airoha_an7581||TARGET_airoha_an7583) +kmod-slic-core +kmod-fxs-core
  FILES:=$(PKG_BUILD_DIR)/pef32001.ko
  AUTOLOAD:=
endef

define KernelPackage/pef32001/description
 MaxLinear PEF32001 DUSLIC-XS driver
endef

define KernelPackage/pef32001/install
	$(INSTALL_DIR) $(1)/etc/modules.d $(1)/lib/firmware
	echo pef32001 > $(1)/etc/modules.d/pef32001
	$(INSTALL_DATA) $(PKG_BUILD_DIR)/DXS_BBD_IBB12.bin $(1)/lib/firmware/
endef

define Build/Prepare
	rm -rf $(PKG_BUILD_DIR)
	mkdir -p $(PKG_BUILD_DIR)
	$(CP) ./src/* $(PKG_BUILD_DIR)/
	$(CP) ./Kbuild $(PKG_BUILD_DIR)/
	$(CP) $(realpath ../../include)/*.h $(PKG_BUILD_DIR)/
endef

define Build/Compile
	+$(KERNEL_MAKE) $(PKG_JOBS) M="$(PKG_BUILD_DIR)" modules
endef

$(eval $(call KernelPackage,pef32001))
