################################################################################
#
# tb100-modules
#
################################################################################

TB100_MODULES_VERSION = 1.0
TB100_MODULES_SITE = $(TOPDIR)/package/tb100-modules/src
TB100_MODULES_SITE_METHOD = local
TB100_MODULES_LICENSE = GPL-2.0
TB100_MODULES_DEPENDENCIES = tb100-kernel-headers

define TB100_MODULES_BUILD_CMDS
	$(MAKE) -C $(TB100_LINUX_DIR) \
		M=$(@D) \
		ARCH=arc \
		CROSS_COMPILE=$(TARGET_CROSS) \
		modules
endef

define TB100_MODULES_INSTALL_TARGET_CMDS
	$(INSTALL) -d $(TARGET_DIR)/lib/modules/3.10.56/extra
	$(INSTALL) -m 0644 $(@D)/*.ko \
		$(TARGET_DIR)/lib/modules/3.10.56/extra
endef

define TB100_MODULES_INSTALL_INIT_SYSV
        $(INSTALL) -D -m 0755 $(TB100_MODULES_PKGDIR)/S10tb100modules \
                $(TARGET_DIR)/etc/init.d/S10tb100modules
endef

$(eval $(generic-package))
