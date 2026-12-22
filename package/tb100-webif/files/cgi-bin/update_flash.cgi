#!/bin/sh
echo "Content-Type: text/plain; charset=utf-8"
echo "Cache-Control: no-cache"
echo ""

TMP_IMG="/tmp/uImage_new.bin"
if [ ! -f "$TMP_IMG" ]; then
  echo "ERROR:Kein geprüftes Image in /tmp gefunden. Bitte neu hochladen."
  exit 1
fi

PART_LIST=$(/usr/sbin/fw_tool list 2>&1)
ACTIVE_PART=$(echo "$PART_LIST" | awk '/uImage/ && /\(2\)/ {print $2}')
TARGET_PART=$(echo "$PART_LIST" | awk '/uImage/ && !/\(2\)/ {print $2; exit}')
[ -z "$TARGET_PART" ] && TARGET_PART="uImage0"

/usr/sbin/fw_tool update -a -n "$TARGET_PART" -f "$TMP_IMG" 2>&1
RET=$?
rm -f "$TMP_IMG"

if [ $RET -eq 0 ]; then
  echo "DONE:$TARGET_PART"
  (sleep 3; reboot) >/dev/null 2>&1 &
else
  echo "ERROR:Flashen fehlgeschlagen (Exit-Code $RET). System bleibt auf $ACTIVE_PART."
fi

