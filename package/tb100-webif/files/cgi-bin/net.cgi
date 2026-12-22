#!/bin/sh
echo "Content-type: text/html; charset=utf-8"
echo ""

POST_DATA=$(dd bs=1 count="${CONTENT_LENGTH:-0}" 2>/dev/null)
urldecode() { printf '%b' "${1//%/\\x}"; }

MODE=$(echo "$POST_DATA" | tr '&' '\n' | sed -n 's/^mode=//p')
IP=$(urldecode "$(echo "$POST_DATA" | tr '&' '\n' | sed -n 's/^ip=//p')")
MASK=$(urldecode "$(echo "$POST_DATA" | tr '&' '\n' | sed -n 's/^mask=//p')")
GW=$(urldecode "$(echo "$POST_DATA" | tr '&' '\n' | sed -n 's/^gw=//p')")

if [ "$MODE" = "static" ] && [ -z "$IP" ]; then
  echo "<html><body><h2 style='color:red'>Fehler: Bitte eine g&uuml;ltige IP-Adresse eingeben!</h2><a href='/cgi-bin/index.cgi'>Zur&uuml;ck</a></body></html>"
  exit 1
fi

mkdir -p /data
cat << CONF > /data/network.conf
MODE="$MODE"
IP="$IP"
MASK="$MASK"
GW="$GW"
CONF
sync

TARGET_IP="${IP:-192.168.1.60}"
echo "<html><body><h2>Gespeichert!</h2><p>Modus: <b>$MODE</b> | IP: <b>$TARGET_IP</b></p><p>Netzwerk wird umgestellt... <a href='http://$TARGET_IP/'>Weiter zur Oberfl&auml;che</a></p></body></html>"

(
  sleep 1
  killall udhcpc 2>/dev/null
  if [ "$MODE" = "static" ]; then
    ifconfig eth0 "$IP" netmask "${MASK:-255.255.255.0}" up
    route del default 2>/dev/null
    [ -n "$GW" ] && route add default gw "$GW"
  else
    ifconfig eth0 up
    udhcpc -b -i eth0 -p /var/run/udhcpc.eth0.pid
  fi
  route add -net 224.0.0.0 netmask 240.0.0.0 dev eth0 2>/dev/null
) >/dev/null 2>&1 &
