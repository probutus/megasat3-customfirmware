################################################################################
#
# tb100-webif
#
################################################################################

TB100_WEBIF_VERSION = 1.0
TB100_WEBIF_SITE = $(TOPDIR)/package/tb100-webif/files
TB100_WEBIF_SITE_METHOD = local
TB100_WEBIF_LICENSE = GPL-2.0

TB100_WEBIF_WWW_DIR = $(TARGET_DIR)/www

define TB100_WEBIF_INSTALL_TARGET_CMDS
	$(INSTALL) -d $(TB100_WEBIF_WWW_DIR)/cgi-bin
	$(INSTALL) -D -m 0644 $(@D)/index.html $(TB100_WEBIF_WWW_DIR)/index.html
	$(INSTALL) -D -m 0644 $(@D)/tv.html $(TB100_WEBIF_WWW_DIR)/tv.html
	$(INSTALL) -D -m 0644 $(@D)/mpegts.min.js $(TB100_WEBIF_WWW_DIR)/mpegts.min.js
	for f in $(@D)/cgi-bin/*; do \
		[ -f "$$f" ] && $(INSTALL) -D -m 0755 "$$f" $(TB100_WEBIF_WWW_DIR)/cgi-bin/$$(basename "$$f"); \
	done
	ln -sf /data/channels.m3u8 $(TB100_WEBIF_WWW_DIR)/channels.m3u8

	$(INSTALL) -d $(TARGET_DIR)/usr/share/minisatip/html
	ln -sf /www/tv.html $(TARGET_DIR)/usr/share/minisatip/html/tv.html
	ln -sf /www/mpegts.min.js $(TARGET_DIR)/usr/share/minisatip/html/mpegts.min.js
	ln -sf /data/channels.m3u8 $(TARGET_DIR)/usr/share/minisatip/html/channels.m3u8
endef

$(eval $(generic-package))

