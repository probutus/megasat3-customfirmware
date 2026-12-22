TB100_KERNEL_HEADERS_VERSION = 3.10.56
TB100_KERNEL_HEADERS_SOURCE = linux-$(TB100_KERNEL_HEADERS_VERSION).tar.xz
TB100_KERNEL_HEADERS_SITE = https://cdn.kernel.org/pub/linux/kernel/v3.x
TB100_KERNEL_HEADERS_LICENSE = GPL-2.0

# Globale Variable für alle externen Modul-Pakete
TB100_LINUX_DIR = $(TB100_KERNEL_HEADERS_DIR)

define TB100_KERNEL_HEADERS_CONFIGURE_CMDS
	$(INSTALL) -m 0644 $(TOPDIR)/board/megasat/ipserver3/linux.config $(@D)/.config
	$(MAKE) -C $(@D) ARCH=arc CROSS_COMPILE=$(TARGET_CROSS) olddefconfig
endef

define TB100_KERNEL_HEADERS_BUILD_CMDS
	$(MAKE) -C $(@D) ARCH=arc CROSS_COMPILE=$(TARGET_CROSS) HOSTCFLAGS="-fcommon" modules_prepare
endef

$(eval $(generic-package))
