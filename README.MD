
Megasat SAT>IP Server 3 – Open-Source Custom Firmware

A modern open-source firmware based on Buildroot and Linux 3.10.56 (ARC700 / Abilis TB100) for the Megasat SAT>IP Server 3 (and hardware-compatible Abilis TB100 / MxL584 8-tuner SAT>IP servers).
This firmware replaces the proprietary vendor stack with up-to-date open-source components (minisatip, open-source frontend drivers for the MaxLinear MxL584, and a native kernel LPU bridge), adding a modern web interface, an integrated channel scanner, and browser-based Live TV. (see storyline.md how we got there)

Features

• Up-to-Date SAT>IP Server (minisatip): Supports DVB-S and DVB-S2 (QPSK / 8PSK),  Mini-DiSEqC / Tone-Burst, Quad, Quattro, • Note: DiSEqC 1.0,Unicable I (EN 50494) & Unicable II / JESS (EN 50607) are NOT supported as the circuity on the megasat board is missing (Link between Allegro and mxl5xx chip for diseqc commands)
• Native Linux DVB Kernel Driver: Direct kernel-space integration of the Abilis TB100 hardware LPU (tb100_adapter.ko, tb100_hydra.ko, mxl584.ko) into dvr0 without userspace overhead.
• The backend kernel modules (LPU, stream processor, mdscr) and the kernel itself are kept in its binary form as no souces are available
• The kernel modules create_fe, tb100_adapter have been rewritten to be compatible to standard Linux dvbapi. The opensource mxl5xx driver has been adapted to work with onboard Allegro voltage controller
* Mxl5xx uses the updated and published firmware available from linuxtv (version A)
• Built-in WebTV (tv.html): Browser-based live streaming (mpegts.js) directly on port 8080 with no external player required.
• Automated Channel Scanner (tb100_scan): Fast on-device NIT/PAT/SDT/PMT scanner generating clean .m3u8 playlists.
• Admin Web Interface (Port 80): Configure LNB/Unicable modes, network settings (DHCP / static IP), channel scans, and dual-boot firmware updates.
• Safe A/B Dual-Boot System (tb100-fwtool): Flash new uImage builds directly via the web interface while keeping the stock firmware partition intact as a factory fallback.
• Safe A/B Dual-Boot System (tb100-fwtool): Flash new uImage builds directly via the web interface while keeping the stock firmware partition intact as a factory fallback.
• ssh console available (root password: megasat)

Hardware Overview

• SoC: Abilis TB100 (Synopsys ARC700 CPU, Softfloat)
• Demodulator / Tuner: MaxLinear MxL584 (8× DVB-S/S2 demodulators)
• LNB Power Supply: 2× Allegro A8297 (I2C2)
• Flash Layout (NAND / MTD):
	• mtd0 / mtd1: Bootloader & U-Boot environment
	• mtd2: Active custom firmware (uImage with embedded initramfs)
	• mtd3: Stock firmware backup / fallback

Initial Installation (Migrating from Stock Firmware via .supg)

To migrate from an unmodified stock firmware, use the standard firmware upgrade page in the vendor web interface with a packaged .supg image:
1. Open the vendor web interface in your browser (using the box's default IP or router DHCP lease).
2. Navigate to Firmware Update / System Upgrade.
3. Select the generated megasat_ipserver3_initial.supg file and start the upgrade. (look in supg folder)
4. Wait approximately 2–3 minutes while the device writes the image to flash and reboots automatically (the status LED turns green once boot is complete).
5. After rebooting, the custom firmware is accessible at:
	• Admin Web Interface: http://<BOX-IP>/
	• WebTV (Live TV): http://<BOX-IP>:8080/tv.html
	• minisatip Status: http://<BOX-IP>:8080/
	• SSH Access: ssh root@<BOX-IP>

Regular Firmware Updates (uImage via Web Interface)

Once the custom firmware is installed, subsequent updates are flashed directly as raw uImage files rather than .supg packages:
1. Open Firmware Update in the admin sidebar (http://<BOX-IP>/cgi-bin/update.cgi).
2. Select the newly built uImage from buildroot/output/images/uImage and click Upload & Verify.
3. After successful CRC32 verification, review the target partition summary (uImage0 / uImage1).
4. Click Flash Now & Reboot. The system writes the uImage to the inactive boot partition, switches the active boot flag, and reboots.

Development & Recovery: Booting via ethboot (Without Flashing)

For risk-free testing of new kernel or rootfs builds, the Abilis TB100 bootloader supports loading a uImage directly into RAM over Ethernet (ethboot) without modifying internal flash:
1. Connect to the serial console (UART, 115200 8N1) or enter the bootloader recovery mode on power-up.
2. Run the ethboot utility on your development host / NAS with the target uImage and network interface:sh
sudo ./ethboot -i eth0 output/images/uImage
Verwende Code mit Vorsicht.
3. Power on (or reset) the SAT>IP server. The bootloader detects the ethboot host, downloads the uImage directly into RAM, and boots it.
4. Power-cycling the device afterwards returns it cleanly to the firmware stored in internal flash.

Building from Source (Buildroot)


Prerequisites (Debian / Ubuntu)

sh
sudo apt-get update
sudo apt-get install -y build-essential git bc bison flex libssl-dev \
  libncurses-dev unzip rsync wget cpio python3 u-boot-tools
Verwende Code mit Vorsicht.

Build Steps

sh
cd buildroot
make megasat_ipserver3_defconfig
make

Once completed, the output artifacts are located in output/images/:
• uImage – Directly flashable kernel + initramfs image (for update.cgi and ethboot)
• *.supg – Initial installation package for migrating from stock firmware

Rebuilding Individual Project Packages

• Kernel Modules (tb100_adapter, tb100_hydra, mxl584):sh
make tb100-modules-rsync && make tb100-modules-rebuild && make
Verwende Code mit Vorsicht.
• System Tools (tb100_scan, tb100-fwtool):sh
make tb100-tools-rsync && make tb100-tools-rebuild && make
Verwende Code mit Vorsicht.
• Web Interface (index.cgi, scan.cgi, tv.html):sh
make tb100-webif-rsync && make tb100-webif-rebuild && make
Verwende Code mit Vorsicht.

Repository Structure

• board/megasat/ipserver3/ – Board defconfig (megasat_ipserver3_defconfig), kernel config, BusyBox fragment, post_build.sh, post-image.sh, and rootfs-overlay/ (init scripts S40network, S80httpd, S90minisatip).
• package/tb100-modules/ – Out-of-tree Linux kernel modules for the Abilis TB100 platform, MaxLinear MxL584, and the native LPU-to-DVR ringbuffer bridge.
• package/tb100-tools/ – Userspace utilities (tb100_scan for DVB-S/S2 NIT scanning, tb100-fwtool for A/B partition management).
• package/tb100-webif/ – CGI admin web interface and browser-based WebTV player (tv.html).
