################################################################################
#
# tb100-dvb-shim
#
################################################################################

TB100_DVB_SHIM_VERSION = 1.0
TB100_DVB_SHIM_SITE = $(TOPDIR)/package/tb100-dvb-shim/src
TB100_DVB_SHIM_SITE_METHOD = local
TB100_DVB_SHIM_INSTALL_STAGING = NO

define TB100_DVB_SHIM_BUILD_CMDS
	$(TARGET_CC) $(TARGET_CFLAGS) -O2 -Wall -fPIC \
		$(@D)/libtb100_dvb_shim.c \
		-shared -o $(@D)/libtb100_dvb_shim.so -ldl -lpthread
endef

define TB100_DVB_SHIM_INSTALL_TARGET_CMDS
	$(INSTALL) -D -m 0755 $(@D)/libtb100_dvb_shim.so \
		$(TARGET_DIR)/usr/lib/libtb100_dvb_shim.so
endef

$(eval $(generic-package))

