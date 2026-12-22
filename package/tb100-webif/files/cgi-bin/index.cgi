#!/bin/sh
PATH="/sbin:/usr/sbin:/bin:/usr/bin"
echo "Content-type: text/html; charset=utf-8"
echo ""

# Standardwerte setzen & gespeicherte Werte laden
MODE="dhcp"
IP=""
MASK="255.255.255.0"
GW=""
[ -f /data/network.conf ] && . /data/network.conf

LNB_MODE="quad"
[ -f /data/lnb.conf ] && . /data/lnb.conf

SEL_QUAD=""; SEL_MINI=""; SEL_QUATTRO=""
case "$LNB_MODE" in
  minidiseqc|toneburst) SEL_MINI="selected" ;;
  quattro) SEL_QUATTRO="selected" ;;
  *) SEL_QUAD="selected" ;;
esac

CUR_IP=$(/sbin/ip addr show eth0 2>/dev/null | awk '/inet / {print $2}' | cut -d/ -f1)
CH_CNT=0
[ -f /data/channels.m3u8 ] && CH_CNT=$(grep -c '^#EXTINF' /data/channels.m3u8 2>/dev/null)

cat << HTML
<!DOCTYPE html>
<html lang="de">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>Megasat SAT&gt;IP Server 3 – Admin</title>
<style>
  :root {
    --bg: #0f172a;
    --sidebar: #111827;
    --card: #1e293b;
    --border: #334155;
    --text: #f1f5f9;
    --muted: #94a3b8;
    --accent: #38bdf8;
    --accent-hover: #0284c7;
    --danger: #ef4444;
    --danger-hover: #dc2626;
    --input-bg: #0f172a;
  }
  * { box-sizing: border-box; }
  body {
    margin: 0;
    font-family: -apple-system, BlinkMacSystemFont, "Segoe UI", Roboto, sans-serif;
    background: var(--bg);
    color: var(--text);
    display: flex;
    min-height: 100vh;
  }
  .sidebar {
    width: 240px;
    background: var(--sidebar);
    border-right: 1px solid var(--border);
    padding: 1.5rem 1rem;
    display: flex;
    flex-direction: column;
    gap: 0.4rem;
    flex-shrink: 0;
  }
  .brand {
    font-size: 1.15rem;
    font-weight: 700;
    color: var(--accent);
    padding: 0 0.75rem 1rem 0.75rem;
    border-bottom: 1px solid var(--border);
    margin-bottom: 0.75rem;
  }
  .brand span { display: block; font-size: 0.78rem; color: var(--muted); font-weight: 400; margin-top: 0.2rem; }
  .nav-link {
    display: flex;
    align-items: center;
    gap: 0.65rem;
    padding: 0.65rem 0.85rem;
    border-radius: 6px;
    color: var(--text);
    text-decoration: none;
    font-size: 0.92rem;
    font-weight: 500;
    transition: background 0.15s, color 0.15s;
  }
  .nav-link:hover, .nav-link.active {
    background: rgba(56, 189, 248, 0.14);
    color: var(--accent);
  }
  .nav-sep { height: 1px; background: var(--border); margin: 0.6rem 0; }
  .main { flex: 1; padding: 2rem; max-width: 820px; }
  .card {
    background: var(--card);
    border: 1px solid var(--border);
    padding: 1.5rem;
    border-radius: 10px;
    margin-bottom: 1.5rem;
  }
  h1 { font-size: 1.35rem; margin: 0 0 0.8rem 0; }
  h2 { font-size: 1.08rem; margin: 0 0 1rem 0; padding-bottom: 0.5rem; border-bottom: 1px solid var(--border); color: var(--accent); }
  .status-bar {
    display: flex;
    flex-wrap: wrap;
    gap: 1rem;
    background: rgba(56, 189, 248, 0.08);
    border: 1px solid rgba(56, 189, 248, 0.25);
    padding: 0.75rem 1rem;
    border-radius: 8px;
    font-size: 0.9rem;
  }
  .status-item span { color: var(--muted); }
  label { display: block; margin-top: 0.9rem; font-size: 0.9rem; font-weight: 600; color: #cbd5e1; }
  input[type=text], select {
    width: 100%;
    padding: 0.55rem 0.7rem;
    margin-top: 0.3rem;
    background: var(--input-bg);
    border: 1px solid var(--border);
    border-radius: 6px;
    color: var(--text);
    font-size: 0.95rem;
  }
  input[type=text]:focus, select:focus { outline: none; border-color: var(--accent); }
  input[type=file] { margin-top: 0.5rem; color: var(--muted); }
  .grid { display: grid; grid-template-columns: 1fr 1fr; gap: 0.75rem; margin-top: 0.5rem; }
  .hint { font-size: 0.83rem; color: var(--muted); margin-top: 0.35rem; }
  button {
    margin-top: 1.25rem;
    padding: 0.65rem 1.3rem;
    background: var(--accent);
    color: #0f172a;
    border: none;
    border-radius: 6px;
    cursor: pointer;
    font-size: 0.95rem;
    font-weight: 700;
  }
  button:hover { background: var(--accent-hover); color: #fff; }
  button.danger { background: var(--danger); color: #fff; }
  button.danger:hover { background: var(--danger-hover); }
  pre {
    background: var(--input-bg);
    border: 1px solid var(--border);
    padding: 0.85rem;
    border-radius: 6px;
    font-size: 0.82rem;
    color: #cbd5e1;
    overflow-x: auto;
  }
  @media (max-width: 720px) {
    body { flex-direction: column; }
    .sidebar { width: 100%; border-right: none; border-bottom: 1px solid var(--border); }
    .main { padding: 1rem; }
    .grid { grid-template-columns: 1fr; }
  }
</style>
</head>
<body>

<nav class="sidebar">
  <div class="brand">
    Megasat SAT&gt;IP 3
    <span>Custom Linux Firmware</span>
  </div>
  <a class="nav-link active" href="/cgi-bin/index.cgi">&#9881; Einstellungen &amp; LNB</a>
  <a class="nav-link" href="#network">&#127760; Netzwerkkonfiguration</a>
  <a class="nav-link" href="/cgi-bin/scan.cgi">&#128269; Sendersuchlauf</a>
  <div class="nav-sep"></div>
  <a class="nav-link" href="#" onclick="location.href='http://'+location.hostname+':8080/tv.html'; return false;">&#128250; Live-TV (WebTV)</a>
  <a class="nav-link" href="#" onclick="location.href='http://'+location.hostname+':8080'; return false;">&#128225; minisatip Status (:8080)</a>
  <div class="nav-sep"></div>
  <a class="nav-link" href="/cgi-bin/update.cgi">&#128190; Firmware-Update</a>
</nav>

<main class="main">
  <div class="card">
    <h1>Systemübersicht</h1>
    <div class="status-bar">
      <div class="status-item"><span>IP-Adresse:</span> <b>${CUR_IP:-unbekannt}</b></div>
      <div class="status-item"><span>Netzwerk:</span> <b>$MODE</b></div>
      <div class="status-item"><span>LNB-Modus:</span> <b>$LNB_MODE</b></div>
      <div class="status-item"><span>Senderliste:</span> <b>$CH_CNT Kan&auml;le</b></div>
    </div>
  </div>

  <div class="card" id="lnb">
    <h2>LNB-Konfiguration</h2>
    <form action="/cgi-bin/lnb.cgi" method="post">
      <label>LNB-Typ / Betriebsart:</label>
      <select name="lnb_mode" id="lnb_mode">
        <option value="quad" $SEL_QUAD>Universal / Quad-LNB (Standard, 13/18V &amp; 22kHz)</option>
        <option value="minidiseqc" $SEL_MINI>Mini-DiSEqC / Tone-Burst A/B (2 Satelliten via 22kHz)</option>
        <option value="quattro" $SEL_QUATTRO>Quattro-LNB (Multischalter / 4 feste Ebenen, 8 Tuner)</option>
      </select>
      <div class="hint">Hinweis: Unicable I/II und DiSEqC 1.x werden hardwareseitig (fehlende DiSEqC-Modulationsleitung auf der Platine) nicht unterst&uuml;tzt.</div>
      <button type="submit">LNB-Einstellungen speichern &amp; minisatip neu starten</button>
    </form>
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
      <button type="submit">Netzwerk speichern &amp; anwenden</button>
    </form>
  </div>

  <div class="card" id="firmware">
    <h2>Firmware-Update (A/B Dual-Boot)</h2>
    <pre>$(/usr/sbin/tb100-fwtool --print 2>/dev/null)</pre>
    <p class="hint">Wechsle zur Update-Seite, um ein neues <code>uImage</code> hochzuladen und zu flashen. <code>mtd3</code> bleibt als Werks-Fallback erhalten.</p>
    <a href="/cgi-bin/update.cgi" style="display:inline-block;margin-top:0.8rem;padding:0.65rem 1.3rem;background:var(--danger);color:#fff;text-decoration:none;border-radius:6px;font-weight:700;">Firmware-Update &ouml;ffnen &rarr;</a>
  </div>
</main>

</body>
</html>
HTML

