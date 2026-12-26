#!/bin/sh
PATH="/sbin:/usr/sbin:/bin:/usr/bin"
echo "Content-type: text/html; charset=utf-8"
echo ""

CUR_IP=$(/sbin/ip addr show eth0 2>/dev/null | awk '/inet / {print $2}' | cut -d/ -f1)
CH_CNT=0
[ -f /data/channels.m3u8 ] && CH_CNT=$(grep -c '^#EXTINF' /data/channels.m3u8 2>/dev/null)

# POST-Verarbeitung (Speichern & Anwenden)
if [ "$REQUEST_METHOD" = "POST" ]; then
  POST_DATA=$(dd bs=1 count="${CONTENT_LENGTH:-0}" 2>/dev/null)
  urldecode() { printf '%b' "${1//%/\\x}"; }

  MODE=$(echo "$POST_DATA" | tr '&' '\n' | sed -n 's/^mode=//p')
  IP=$(urldecode "$(echo "$POST_DATA" | tr '&' '\n' | sed -n 's/^ip=//p')")
  MASK=$(urldecode "$(echo "$POST_DATA" | tr '&' '\n' | sed -n 's/^mask=//p')")
  GW=$(urldecode "$(echo "$POST_DATA" | tr '&' '\n' | sed -n 's/^gw=//p')")

  if [ "$MODE" = "static" ] && [ -z "$IP" ]; then
    cat << HTML
<!DOCTYPE html><html lang="de"><head><meta charset="utf-8"><title>Fehler</title>
<style>body{background:#0f172a;color:#f1f5f9;font-family:sans-serif;padding:2rem;}a{color:#38bdf8;}</style></head>
<body><h2 style="color:#ef4444;">Fehler: Bitte eine gültige IP-Adresse eingeben!</h2>
<a href="/cgi-bin/net.cgi">← Zurück zur Netzwerkkonfiguration</a></body></html>
HTML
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

  TARGET_IP="${IP:-$CUR_IP}"
  [ -z "$TARGET_IP" ] && TARGET_IP="192.168.1.60"

  cat << HTML
<!DOCTYPE html><html lang="de"><head><meta charset="utf-8"><title>Netzwerk gespeichert</title>
<style>body{background:#0f172a;color:#f1f5f9;font-family:sans-serif;padding:2rem;}a{color:#38bdf8;}</style></head>
<body><h2 style="color:#38bdf8;">Gespeichert!</h2>
<p>Modus: <b>$MODE</b> &nbsp;|&nbsp; IP: <b>$TARGET_IP</b></p>
<p>Netzwerk wird umgestellt... <a href="http://$TARGET_IP/cgi-bin/net.cgi">Weiter zur Oberfläche →</a></p>
</body></html>
HTML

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
  exit 0
fi
# GET-Ansicht (Formular anzeigen)
MODE="dhcp"
IP=""
MASK="255.255.255.0"
GW=""
[ -f /data/network.conf ] && . /data/network.conf

SEL_DHCP=""; SEL_STATIC=""
[ "$MODE" = "static" ] && SEL_STATIC="selected" || SEL_DHCP="selected"

cat << HTML
<!DOCTYPE html>
<html lang="de">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>Megasat SAT>IP Server 3 – Netzwerk</title>
<style>
  :root {
    --bg: #0f172a; --sidebar: #111827; --card: #1e293b; --border: #334155;
    --text: #f1f5f9; --muted: #94a3b8; --accent: #38bdf8; --accent-hover: #0284c7;
    --danger: #ef4444; --input-bg: #0f172a;
  }
  * { box-sizing: border-box; }
  body { margin: 0; font-family: -apple-system, BlinkMacSystemFont, "Segoe UI", Roboto, sans-serif;
         background: var(--bg); color: var(--text); display: flex; min-height: 100vh; }
  .sidebar { width: 240px; background: var(--sidebar); border-right: 1px solid var(--border);
             padding: 1.5rem 1rem; display: flex; flex-direction: column; gap: 0.4rem; flex-shrink: 0; }
  .brand { font-size: 1.15rem; font-weight: 700; color: var(--accent);
           padding: 0 0.75rem 1rem 0.75rem; border-bottom: 1px solid var(--border); margin-bottom: 0.75rem; }
  .brand span { display: block; font-size: 0.78rem; color: var(--muted); font-weight: 400; margin-top: 0.2rem; }
  .nav-link { display: flex; align-items: center; gap: 0.65rem; padding: 0.65rem 0.85rem;
              border-radius: 6px; color: var(--text); text-decoration: none; font-size: 0.92rem; font-weight: 500; }
  .nav-link:hover, .nav-link.active { background: rgba(56, 189, 248, 0.14); color: var(--accent); }
  .nav-sep { height: 1px; background: var(--border); margin: 0.6rem 0; }
  .main { flex: 1; padding: 2rem; max-width: 820px; }
  .card { background: var(--card); border: 1px solid var(--border); border-radius: 10px;
          padding: 1.4rem 1.6rem; margin-bottom: 1.4rem; }
  h2 { margin: 0 0 1rem 0; font-size: 1.25rem; color: var(--accent); }
  label { display: block; margin: 0.7rem 0 0.25rem 0; font-size: 0.88rem; color: var(--muted); }
  select, input[type=text] { width: 100%; padding: 0.55rem 0.7rem;
    background: var(--input-bg); border: 1px solid var(--border); border-radius: 6px; color: var(--text); }
  button { display: inline-block; margin-top: 1.2rem; padding: 0.65rem 1.3rem;
    background: var(--accent); color: #0f172a; border: 0; border-radius: 6px;
    font-weight: 700; cursor: pointer; }
  .hint { font-size: 0.82rem; color: var(--muted); margin-top: 0.4rem; }
</style>
</head>
<body>
<aside class="sidebar">
  <div class="brand">Megasat SAT>IP 3<span>Admin</span></div>
  <a class="nav-link" href="/cgi-bin/index.cgi">Übersicht</a>
  <a class="nav-link" href="/cgi-bin/lnb.cgi">LNB / Tuner</a>
  <a class="nav-link" href="/cgi-bin/scan.cgi">Sendersuchlauf</a>
  <a class="nav-link active" href="/cgi-bin/net.cgi">Netzwerk</a>
  <a class="nav-link" href="/cgi-bin/update.cgi">Firmware</a>
  <a class="nav-link" href="/cgi-bin/debug.cgi">Debug</a>
  <div class="nav-sep"></div>
  <a class="nav-link" href="http://${CUR_IP}:8080/tv.html" target="_blank">Live-TV (WebTV) ↗</a>
  <div class="nav-sep"></div>
  <div class="hint" style="padding:0 0.85rem;">IP: ${CUR_IP:-unbekannt}<br>Kanäle: $CH_CNT</div>
</aside>

<main class="main">
  <div class="card">
    <h2>Aktueller Netzwerkstatus</h2>
    <p>Aktive IP-Adresse: <b>${CUR_IP:-unbekannt}</b></p>
    <p>Konfigurierter Modus: <b>$MODE</b></p>
  </div>

  <div class="card">
    <h2>Netzwerkkonfiguration</h2>
    <form action="/cgi-bin/net.cgi" method="post">
      <label>Modus:</label>
      <select name="mode">
        <option value="dhcp" $SEL_DHCP>DHCP (Automatisch)</option>
        <option value="static" $SEL_STATIC>Statische IP-Adresse</option>
      </select>
      <label>IP-Adresse (bei Statisch):</label>
      <input type="text" name="ip" value="$IP" placeholder="192.168.1.60">
      <label>Subnetzmaske:</label>
      <input type="text" name="mask" value="${MASK:-255.255.255.0}">
      <label>Gateway:</label>
      <input type="text" name="gw" value="$GW" placeholder="192.168.1.1">
      <button type="submit">Netzwerk speichern & anwenden</button>
    </form>
  </div>
</main>
</body>
</html>
HTML
