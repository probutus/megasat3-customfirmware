#!/bin/sh
echo "Content-type: application/json"
echo "Cache-Control: no-cache"
echo ""

# Erste Zeile von /proc/stat auslesen (cpu user nice system idle iowait irq softirq)
read -r _ user nice sys idle iowait irq softirq _ < /proc/stat
total=$((user + nice + sys + idle + iowait + irq + softirq))
busy=$((total - idle - iowait))

# Load Average & RAM auslesen
read -r load1 load5 load15 _ < /proc/loadavg
mem_total=$(awk '/MemTotal:/ {print $2}' /proc/meminfo)
mem_avail=$(awk '/MemAvailable:/ {print $2}' /proc/meminfo)
[ -z "$mem_avail" ] && mem_avail=$(awk '/MemFree:/ {print $2}' /proc/meminfo)

printf '{"total":%s,"busy":%s,"load1":"%s","load5":"%s","mem_total":%s,"mem_avail":%s}\n' \
  "$total" "$busy" "$load1" "$load5" "${mem_total:-0}" "${mem_avail:-0}"
