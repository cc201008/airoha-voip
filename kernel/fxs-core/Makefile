# SPDX-License-Identifier: GPL-2.0-only
include $(TOPDIR)/rules.mk
include $(INCLUDE_DIR)/kernel.mk

PKG_NAME:=fxs-core
PKG_RELEASE:=1
PKG_LICENSE:=GPL-2.0-only
PKG_MAINTAINER:=ming

PKG_BUILD_DIR:=$(KERNEL_BUILD_DIR)/$(PKG_NAME)
PKG_BUILD_PARALLEL:=1

include $(INCLUDE_DIR)/package.mk

PKG_VERSION:=

define KernelPackage/fxs-core
  SUBMENU:=Voice over IP
  TITLE:=FXS line core with control and PCM devices
  FILES:=$(PKG_BUILD_DIR)/fxs-core.ko
  AUTOLOAD:=
endef

define KernelPackage/fxs-core/description
 FXS line core with control and PCM devices
endef

define KernelPackage/fxs-dummy
  SUBMENU:=Voice over IP
  TITLE:=FXS dummy line for testing
  DEPENDS:=+kmod-fxs-core
  FILES:=$(PKG_BUILD_DIR)/fxs-dummy.ko
  AUTOLOAD:=$(call AutoLoad,50,fxs-dummy)
endef

define KernelPackage/fxs-dummy/description
 FXS dummy line for testing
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

$(eval $(call KernelPackage,fxs-core))
$(eval $(call KernelPackage,fxs-dummy))
