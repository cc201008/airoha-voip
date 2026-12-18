# SPDX-License-Identifier: GPL-2.0-only
include $(TOPDIR)/rules.mk
include $(INCLUDE_DIR)/kernel.mk

PKG_NAME:=an758x-fxs
PKG_RELEASE:=1
PKG_LICENSE:=GPL-2.0-only

PKG_BUILD_DIR:=$(KERNEL_BUILD_DIR)/$(PKG_NAME)
PKG_BUILD_PARALLEL:=1

include $(INCLUDE_DIR)/package.mk

PKG_VERSION:=

define KernelPackage/an758x-fxs
  SUBMENU:=Voice over IP
  TITLE:=AN758x FXS line provider for fxs-core
  DEPENDS:=@(TARGET_airoha_an7581||TARGET_airoha_an7583) +kmod-fxs-core +kmod-an758x-pcm +kmod-slic-core
  FILES:=$(PKG_BUILD_DIR)/an758x-fxs.ko
  AUTOLOAD:=
endef

define KernelPackage/an758x-fxs/description
 AN758x FXS line provider for fxs-core
endef

define KernelPackage/an758x-fxs/install
	$(INSTALL_DIR) $(1)/etc/modules.d
	echo an758x-fxs > $(1)/etc/modules.d/an758x-fxs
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

$(eval $(call KernelPackage,an758x-fxs))
