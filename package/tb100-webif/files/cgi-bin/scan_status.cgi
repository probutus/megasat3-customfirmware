#!/bin/sh
echo "Content-Type: text/plain; charset=utf-8"
echo "Cache-Control: no-cache"
echo ""
[ -f /tmp/scan.log ] && cat /tmp/scan.log

