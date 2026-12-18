# SPDX-License-Identifier: GPL-2.0-only
include $(TOPDIR)/rules.mk
include $(INCLUDE_DIR)/kernel.mk

PKG_NAME:=slic-core
PKG_RELEASE:=1
PKG_LICENSE:=GPL-2.0-only

PKG_BUILD_DIR:=$(KERNEL_BUILD_DIR)/$(PKG_NAME)
PKG_BUILD_PARALLEL:=1

include $(INCLUDE_DIR)/package.mk

PKG_VERSION:=

define KernelPackage/slic-core
  SUBMENU:=Voice over IP
  TITLE:=SLIC transport and device core
  DEPENDS:=@(TARGET_airoha_an7581||TARGET_airoha_an7583)
  FILES:=$(PKG_BUILD_DIR)/slic-core.ko
  AUTOLOAD:=
endef

define KernelPackage/slic-core/description
 SLIC transport and device core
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

$(eval $(call KernelPackage,slic-core))
