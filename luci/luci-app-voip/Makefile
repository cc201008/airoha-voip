include $(TOPDIR)/rules.mk

LUCI_TITLE:=LuCI VoIP / SIP configuration
LUCI_DEPENDS:=+luci-base +asterisk +asterisk-chan-fxs \
	+asterisk-pjsip +asterisk-res-pjproject +ip-full
PKG_VERSION:=0.2.4
PKG_RELEASE:=1
PKG_PO_VERSION:=0.2.4
PKG_LICENSE:=Apache-2.0

define Package/luci-app-voip/conffiles
/etc/config/voip
endef

define Build/Prepare/luci-app-voip
	$(INSTALL_DIR) $(PKG_BUILD_DIR)/root/etc/config
	$(CP) $(PKG_BUILD_DIR)/root/usr/share/voip/voip.default \
		$(PKG_BUILD_DIR)/root/etc/config/voip
endef

include $(TOPDIR)/feeds/luci/luci.mk

# call BuildPackage - OpenWrt buildroot signature
