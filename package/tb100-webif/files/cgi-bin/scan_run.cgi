#!/bin/sh
echo "Content-type: text/html; charset=utf-8"
echo ""

if [ "$REQUEST_METHOD" = "POST" ]; then
  POST_DATA=$(dd bs=1 count="${CONTENT_LENGTH:-0}" 2>/dev/null)
  urldecode() { printf '%b' "${1//%/\\x}"; }

  SAT1=$(urldecode "$(echo "$POST_DATA" | tr '&' '\n' | sed -n 's/^sat1=//p')")
  SAT2=$(urldecode "$(echo "$POST_DATA" | tr '&' '\n' | sed -n 's/^sat2=//p')")
  SAT3=$(urldecode "$(echo "$POST_DATA" | tr '&' '\n' | sed -n 's/^sat3=//p')")
  SAT4=$(urldecode "$(echo "$POST_DATA" | tr '&' '\n' | sed -n 's/^sat4=//p')")

  mkdir -p /data
  cat << CONF > /data/sat.conf
SAT1="${SAT1:-none}"
SAT2="${SAT2:-none}"
SAT3="${SAT3:-none}"
SAT4="${SAT4:-none}"
CONF
  sync

  if ! pidof tb100_scan >/dev/null 2>&1; then
    (
      exec </dev/null >/tmp/scan.log 2>&1
      echo "Satelliten-Konfiguration in /data/sat.conf gespeichert."
      echo "Stoppe minisatip und raeume RAM frei..."
      /etc/init.d/S90minisatip stop
      sleep 1
      killall -9 minisatip tb100_scan 2>/dev/null
      sync
      echo 3 > /proc/sys/vm/drop_caches 2>/dev/null

      HOST_IP=$(ip -4 addr show eth0 2>/dev/null | awk '/inet / {print $2}' | cut -d/ -f1)
      [ -z "$HOST_IP" ] && HOST_IP="192.168.1.60"

      rm -f /tmp/scan_src_*.m3u8
      TOTAL=0

      # Passenden Adapter zum aktiven Port aus /data/lnb.conf bestimmen:
      # Tuner 0 (RFIN4) -> adapter 0, Tuner 1 (RFIN3) -> adapter 1,
      # Tuner 2 (RFIN2) -> adapter 2, Tuner 3 (RFIN1) -> adapter 3
      SCAN_ADAPTER=0
      if [ -f /data/lnb.conf ]; then
        . /data/lnb.conf
        if   [ $((ACTIVE_PORTS & 1)) -ne 0 ]; then SCAN_ADAPTER=0
        elif [ $((ACTIVE_PORTS & 2)) -ne 0 ]; then SCAN_ADAPTER=1
        elif [ $((ACTIVE_PORTS & 4)) -ne 0 ]; then SCAN_ADAPTER=2
        elif [ $((ACTIVE_PORTS & 8)) -ne 0 ]; then SCAN_ADAPTER=3
        else SCAN_ADAPTER=${DEFAULT_TUNER:-0}
        fi
      fi

      scan_port() {
        SRC="$1"
        SAT="$2"
        [ -z "$SAT" ] || [ "$SAT" = "none" ] && return

        case "$SAT" in
          19.2E) FREQ=11837; POL=h; SR=27500; MSYS=dvbs ;;
          13.0E) FREQ=11158; POL=v; SR=27500; MSYS=dvbs2 ;;
          28.2E) FREQ=10773; POL=h; SR=22000; MSYS=dvbs ;;
          23.5E) FREQ=12070; POL=h; SR=27500; MSYS=dvbs ;;
          9.0E)  FREQ=11727; POL=v; SR=27500; MSYS=dvbs2 ;;
          0.8W)  FREQ=11862; POL=h; SR=28000; MSYS=dvbs ;;
          42.0E) FREQ=11837; POL=v; SR=30000; MSYS=dvbs2 ;;
          *)     return ;;
        esac

        echo "=========================================="
        echo "Scanne Port $SRC ($SAT) ab $FREQ MHz $POL..."
        /usr/bin/tb100_scan -a "$SCAN_ADAPTER" -s "$SRC" -f "$FREQ" -p "$POL" -r "$SR" -m "$MSYS" -i "$HOST_IP" -o "/tmp/scan_src_${SRC}.m3u8"
        if [ -f "/tmp/scan_src_${SRC}.m3u8" ]; then
          CNT=$(grep -c '^#EXTINF' "/tmp/scan_src_${SRC}.m3u8" 2>/dev/null)
          TOTAL=$((TOTAL + CNT))
        fi
      }

      scan_port 1 "$SAT1"
      scan_port 2 "$SAT2"
      scan_port 3 "$SAT3"
      scan_port 4 "$SAT4"

      if [ "$TOTAL" -gt 0 ]; then
        echo "#EXTM3U" > /data/channels.m3u8.new
        for F in /tmp/scan_src_*.m3u8; do
          [ -f "$F" ] && grep -v '^#EXTM3U' "$F" >> /data/channels.m3u8.new
        done
        mv /data/channels.m3u8.new /data/channels.m3u8
        ln -sf /data/channels.m3u8 /www/channels.m3u8
        mkdir -p /usr/share/minisatip/html
        ln -sf /data/channels.m3u8 /usr/share/minisatip/html/channels.m3u8
        sync
        echo "=========================================="
        echo "ERFOLG: Insgesamt $TOTAL Kanäle in /data/channels.m3u8 gespeichert."
      else
        echo "HINWEIS: Keine neuen Sender gefunden. Bisherige Senderliste bleibt erhalten."
      fi

      echo "Starte minisatip wieder..."
      /etc/init.d/S90minisatip start
    ) &
  fi
fi

DONE=0
grep -q "Starte minisatip wieder" /tmp/scan.log 2>/dev/null && DONE=1

cat << HTML
<!DOCTYPE html>
<html lang="de">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
$([ "$DONE" -eq 0 ] && echo '<meta http-equiv="refresh" content="3;url=/cgi-bin/scan_run.cgi">')
<title>Suchlauf läuft – Megasat SAT&gt;IP 3</title>
<style>
  body {
    margin: 0;
    padding: 2rem;
    font-family: -apple-system, BlinkMacSystemFont, "Segoe UI", Roboto, sans-serif;
    background: #0f172a;
    color: #f1f5f9;
  }
  .card {
    max-width: 820px;
    margin: 0 auto;
    background: #1e293b;
    border: 1px solid #334155;
    padding: 1.5rem;
    border-radius: 10px;
  }
  h1 { font-size: 1.3rem; margin-top: 0; color: #38bdf8; }
  pre {
    background: #0f172a;
    border: 1px solid #334155;
    padding: 1rem;
    border-radius: 6px;
    font-size: 0.84rem;
    color: #cbd5e1;
    max-height: 460px;
    overflow-y: auto;
    white-space: pre-wrap;
  }
  .btn {
    display: inline-block;
    margin-top: 1rem;
    margin-right: 0.7rem;
    padding: 0.65rem 1.2rem;
    background: #38bdf8;
    color: #0f172a;
    text-decoration: none;
    border-radius: 6px;
    font-weight: 700;
  }
</style>
</head>
<body>
<div class="card">
  <h1>$([ "$DONE" -eq 1 ] && echo "Sendersuchlauf abgeschlossen" || echo "Sendersuchlauf l&auml;uft...")</h1>
  <pre>$([ -f /tmp/scan.log ] && cat /tmp/scan.log || echo "Initialisiere Suchlauf...")</pre>
  <div>
    <a class="btn" href="/cgi-bin/scan.cgi">&larr; Zur&uuml;ck zum Suchlauf</a>
    <a class="btn" href="#" onclick="location.href='http://'+location.hostname+':8080/tv.html'; return false;">&#128250; Live-TV &ouml;ffnen</a>
  </div>
</div>
</body>
</html>
HTML
