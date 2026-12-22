#!/bin/sh
echo "Content-Type: text/plain; charset=utf-8"
echo ""
rm -f /tmp/fw_upload.raw /tmp/uImage_new.bin
/etc/init.d/S90minisatip start >/dev/null 2>&1
echo "CANCELED"

