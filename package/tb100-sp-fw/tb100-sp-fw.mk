################################################################################
#
# tb100-sp-fw
#
################################################################################

TB100_SP_FW_VERSION = 1.0
TB100_SP_FW_SITE = $(TOPDIR)/package/tb100-sp-fw/src
TB100_SP_FW_SITE_METHOD = local
TB100_SP_FW_LICENSE = GPL-2.0

define TB100_SP_FW_BUILD_CMDS
	$(TARGET_MAKE_ENV) $(MAKE) -C $(@D) \
		CC="$(TARGET_CC)" \
		OBJCOPY="$(TARGET_OBJCOPY)" \
		all
endef

define TB100_SP_FW_INSTALL_TARGET_CMDS
	$(INSTALL) -D -m 0644 $(@D)/tb100_sp_fw.hex \
		$(TARGET_DIR)/lib/firmware/tb100_sp_fw.hex

	$(INSTALL) -D -m 0755 $(@D)/sp_mbox_test \
		$(TARGET_DIR)/usr/bin/sp_mbox_test
endef

$(eval $(generic-package))
