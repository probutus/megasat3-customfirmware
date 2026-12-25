#!/bin/sh
PATH="/sbin:/usr/sbin:/bin:/usr/bin"
echo "Content-type: text/html; charset=utf-8"
echo ""

# Standardwerte
MODE="dhcp"
IP=""
MASK="255.255.255.0"
GW=""
[ -f /data/network.conf ] && . /data/network.conf

# Neue LNB-Config laden
LNB_MODE="single"
DEFAULT_TUNER=0
ACTIVE_PORTS=0
VOLTAGE_BOOST=1
[ -f /data/lnb.conf ] && . /data/lnb.conf

CUR_IP=$(/sbin/ip addr show eth0 2>/dev/null | awk '/inet / {print $2}' | cut -d/ -f1)
CH_CNT=0
[ -f /data/channels.m3u8 ] && CH_CNT=$(grep -c '^#EXTINF' /data/channels.m3u8 2>/dev/null)

# DHCP/Static selection helpers
SEL_DHCP=""; SEL_STATIC=""
[ "$MODE" = "static" ] && SEL_STATIC="selected" || SEL_DHCP="selected"

cat << HTML
<!DOCTYPE html>
<html lang="de">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>Megasat SAT>IP Server 3 – Admin</title>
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
  select, input[type=text], input[type=number] { width: 100%; padding: 0.55rem 0.7rem;
    background: var(--input-bg); border: 1px solid var(--border); border-radius: 6px; color: var(--text); }
  button, .btn { display: inline-block; margin-top: 1rem; padding: 0.65rem 1.3rem;
    background: var(--accent); color: #0f172a; border: 0; border-radius: 6px;
    font-weight: 700; text-decoration: none; cursor: pointer; }
  .hint { font-size: 0.82rem; color: var(--muted); margin-top: 0.4rem; }
  pre { background: #0f172a; border: 1px solid var(--border); padding: 0.8rem; border-radius: 6px;
        font-size: 0.8rem; overflow-x: auto; }
</style>
</head>
<body>
<aside class="sidebar">
  <div class="brand">Megasat SAT>IP 3<span>Admin</span></div>
  <a class="nav-link active" href="/cgi-bin/index.cgi">Übersicht</a>
  <a class="nav-link" href="/cgi-bin/lnb.cgi">LNB / Tuner</a>
  <a class="nav-link" href="/cgi-bin/scan.cgi">Sendersuchlauf</a>
  <a class="nav-link" href="/cgi-bin/update.cgi">Firmware</a>
  <div class="nav-sep"></div>
  <div class="hint" style="padding:0 0.85rem;">IP: ${CUR_IP:-unbekannt}<br>Kanäle: $CH_CNT</div>
</aside>

<main class="main">
  <div class="card">
    <h2>Status</h2>
    <p>Aktuelle IP: <b>${CUR_IP:-–}</b></p>
    <p>LNB-Modus: <b>$LNB_MODE</b></p>
    <p>Default-Tuner: <b>$DEFAULT_TUNER</b> &nbsp;·&nbsp; Aktive Ports: <b>$ACTIVE_PORTS</b> &nbsp;·&nbsp; Boost: <b>$VOLTAGE_BOOST</b></p>
    <p>Gespeicherte Kanäle: <b>$CH_CNT</b></p>
    <a class="btn" href="/cgi-bin/lnb.cgi">LNB / Tuner konfigurieren →</a>
  </div>

  <div class="card" id="network">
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

  <div class="card" id="firmware">
    <h2>Firmware-Update (A/B Dual-Boot)</h2>
    <pre>$(/usr/sbin/tb100-fwtool --print 2>/dev/null)</pre>
    <p class="hint">Wechsle zur Update-Seite, um ein neues <code>uImage</code> hochzuladen und zu flashen.</p>
    <a href="/cgi-bin/update.cgi" class="btn" style="background:var(--danger);color:#fff;">Firmware-Update öffnen →</a>
  </div>
</main>
</body>
</html>
HTML
