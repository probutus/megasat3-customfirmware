################################################################################
#
# oscam
#
################################################################################

OSCAM_VERSION = e0deb59ba0a27f3b6d08a92a318756cb715c85b8
OSCAM_SITE = https://git.streamboard.info/common/oscam.git/
OSCAM_SITE_METHOD = git
OSCAM_LICENSE = GPL-3.0
OSCAM_LICENSE_FILES = COPYING

OSCAM_DEPENDENCIES = host-pkgconf

OSCAM_MAKE_OPTS = \
	CROSS="$(TARGET_CROSS)" \
	CONF_DIR="/etc/oscam" \
	EXTRA_CFLAGS="$(TARGET_CFLAGS) -Os" \
	EXTRA_LDFLAGS="$(TARGET_LDFLAGS)"

define OSCAM_CONFIGURE_CMDS
	cd $(@D) && ./config.sh \
		--disable WITH_CARDREADER \
		--disable CARDREADER_PHOENIX \
		--disable CARDREADER_INTERNAL \
		--disable CARDREADER_SMARGO \
		--disable CARDREADER_SMART \
		--disable CARDREADER_PCSC \
		--enable HAVE_DVBAPI \
		--disable WEBIF_JQUERY \
		--disable MODULE_GBOX \
		--disable MODULE_RADEGAST \
		--disable MODULE_SERIAL \
		--disable MODULE_MONITOR
endef

define OSCAM_BUILD_CMDS
	$(TARGET_MAKE_ENV) $(MAKE) -C $(@D) $(OSCAM_MAKE_OPTS)
endef

define OSCAM_INSTALL_TARGET_CMDS
	$(INSTALL) -D -m 0755 $(firstword $(wildcard $(@D)/Distribution/oscam-*[!-debug])) $(TARGET_DIR)/usr/bin/oscam
	$(INSTALL) -d -m 0755 $(TARGET_DIR)/etc/oscam
endef

define OSCAM_INSTALL_INIT_SYSV
	$(INSTALL) -D -m 0755 package/oscam/S85oscam $(TARGET_DIR)/etc/init.d/S85oscam
endef

$(eval $(generic-package))


