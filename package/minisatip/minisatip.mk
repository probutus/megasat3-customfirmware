################################################################################
#
# minisatip
#
################################################################################

MINISATIP_VERSION = v2.0.215
MINISATIP_SITE = $(call github,catalinii,minisatip,$(MINISATIP_VERSION))
MINISATIP_LICENSE = GPL-2.0
MINISATIP_LICENSE_FILES = COPYING
MINISATIP_DEPENDENCIES += libdvbcsa

MINISATIP_CONF_OPTS = \
	-DCXX23=OFF \
	-DSTATIC=OFF \
	-DNETCVCLIENT=0 \
	-DSRT=0 \
	-DDVBCSA=1 \
	-DDVBCA=0 \
	-DDDCI=0 -DCMAKE_EXE_LINKER_FLAGS="-no-pie"


define MINISATIP_INSTALL_TARGET_CMDS
	$(INSTALL) -D -m 0755 $(@D)/minisatip $(TARGET_DIR)/usr/bin/minisatip
	mkdir -p $(TARGET_DIR)/usr/share/minisatip
	cp -r $(@D)/html $(TARGET_DIR)/usr/share/minisatip/
endef

define MINISATIP_INSTALL_INIT_SYSV
        $(INSTALL) -D -m 0755 package/minisatip/S90minisatip $(TARGET_DIR)/etc/init.d/S90minisatip
endef

$(eval $(cmake-package))
