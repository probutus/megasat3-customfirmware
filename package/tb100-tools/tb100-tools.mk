################################################################################
#
# tb100-tools
#
################################################################################

TB100_TOOLS_VERSION = 1.0
TB100_TOOLS_SITE = $(TOPDIR)/package/tb100-tools/src
TB100_TOOLS_SITE_METHOD = local
TB100_TOOLS_LICENSE = GPL-2.0

define TB100_TOOLS_BUILD_CMDS
	$(TARGET_MAKE_ENV) $(MAKE) $(TARGET_CONFIGURE_OPTS) -C $(@D) all
endef

define TB100_TOOLS_INSTALL_TARGET_CMDS
	$(TARGET_MAKE_ENV) $(MAKE) DESTDIR=$(TARGET_DIR) -C $(@D) install
endef

$(eval $(generic-package))

