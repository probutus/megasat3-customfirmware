#!/bin/sh
PATH="/sbin:/usr/sbin:/bin:/usr/bin"

# Schneller Ajax-Endpunkt für Live-Log & Status
if [ "$QUERY_STRING" = "log=1" ]; then
  echo "Content-type: text/plain; charset=utf-8"
  echo "Cache-Control: no-cache"
  echo ""
  RUNNING=0
  if pidof tb100_scan >/dev/null 2>&1; then
    RUNNING=1
  elif [ -f /tmp/scan.log ] && ! grep -q "Starte minisatip wieder" /tmp/scan.log 2>/dev/null; then
    RUNNING=1
  fi
  echo "STATUS=$RUNNING"
  [ -f /tmp/scan.log ] && cat /tmp/scan.log || echo "Noch kein Suchlauf in dieser Sitzung gestartet."
  exit 0
fi

echo "Content-type: text/html; charset=utf-8"
echo ""

SAT1="19.2E"
SAT2="13.0E"
[ -f /data/sat.conf ] && . /data/sat.conf

CUR_IP=$(/sbin/ip addr show eth0 2>/dev/null | awk '/inet / {print $2}' | cut -d/ -f1)
CH_CNT=0
[ -f /data/channels.m3u8 ] && CH_CNT=$(grep -c '^#EXTINF' /data/channels.m3u8 2>/dev/null)

SCAN_RUNNING=0
if pidof tb100_scan >/dev/null 2>&1; then
  SCAN_RUNNING=1
elif [ -f /tmp/scan.log ] && ! grep -q "Starte minisatip wieder" /tmp/scan.log 2>/dev/null; then
  SCAN_RUNNING=1
fi

sat_options() {
  CUR="$1"
  for OPT in \
    "none|Nicht belegt / Aus" \
    "19.2E|Astra 19.2° Ost (Deutschland / Europa)" \
    "13.0E|Eutelsat Hotbird 13.0° Ost" \
    "28.2E|Astra 28.2° Ost (UK / Freesat)" \
    "23.5E|Astra 23.5° Ost (Benelux / Osteuropa)" \
    "9.0E|Eutelsat 9B 9.0° Ost" \
    "0.8W|Thor / Intelsat 0.8° West" \
    "42.0E|Türksat 42.0° Ost"
  do
    VAL="${OPT%%|*}"
    LBL="${OPT#*|}"
    SEL=""
    [ "$CUR" = "$VAL" ] && SEL="selected"
    echo "<option value=\"$VAL\" $SEL>$LBL</option>"
  done
}

cat << HTML
<!DOCTYPE html>
<html lang="de">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>Sendersuchlauf – Megasat SAT&gt;IP 3</title>
<style>
  :root {
    --bg: #0f172a; --sidebar: #111827; --card: #1e293b; --border: #334155;
    --text: #f1f5f9; --muted: #94a3b8; --accent: #38bdf8; --accent-hover: #0284c7;
    --input-bg: #0f172a; --warn: #f59e0b;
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
  .card { background: var(--card); border: 1px solid var(--border); padding: 1.5rem;
          border-radius: 10px; margin-bottom: 1.5rem; }
  h1 { font-size: 1.35rem; margin: 0 0 0.8rem 0; }
  h2 { font-size: 1.08rem; margin: 0; color: var(--accent); }
  label { display: block; margin-top: 0.9rem; font-size: 0.9rem; font-weight: 600; color: #cbd5e1; }
  select { width: 100%; padding: 0.55rem 0.7rem; margin-top: 0.3rem;
           background: var(--input-bg); border: 1px solid var(--border); border-radius: 6px;
           color: var(--text); font-size: 0.95rem; }
  .hint { font-size: 0.85rem; color: var(--muted); margin-top: 0.4rem; line-height: 1.45; }
  .banner { background: rgba(245, 158, 11, 0.15); border: 1px solid var(--warn); color: #fcd34d;
            padding: 0.85rem 1rem; border-radius: 6px; margin-bottom: 1rem; font-size: 0.9rem; }
  button { margin-top: 1.3rem; padding: 0.7rem 1.4rem; background: var(--accent); color: #0f172a;
           border: none; border-radius: 6px; cursor: pointer; font-size: 0.95rem; font-weight: 700; }
  button:hover { background: var(--accent-hover); color: #fff; }
  button:disabled { opacity: 0.5; cursor: not-allowed; }
  pre { background: var(--input-bg); border: 1px solid var(--border); padding: 1rem;
        border-radius: 6px; font-size: 0.83rem; color: #cbd5e1; max-height: 360px;
        overflow-y: auto; white-space: pre-wrap; margin-top: 0.8rem; }
</style>
</head>
<body>

<aside class="sidebar">
  <div class="brand">Megasat SAT&gt;IP 3<span>Admin</span></div>
  <a class="nav-link" href="/cgi-bin/index.cgi">Übersicht</a>
  <a class="nav-link" href="/cgi-bin/lnb.cgi">LNB / Tuner</a>
  <a class="nav-link active" href="/cgi-bin/scan.cgi">Sendersuchlauf</a>
  <a class="nav-link" href="/cgi-bin/net.cgi">Netzwerk</a>
  <a class="nav-link" href="/cgi-bin/update.cgi">Firmware</a>
  <a class="nav-link" href="/cgi-bin/debug.cgi">Debug</a>
  <div class="nav-sep"></div>
  <a class="nav-link" href="http://${CUR_IP}:8080/tv.html" target="_blank">Live-TV (WebTV) ↗</a>
  <div class="nav-sep"></div>
  <div class="hint" style="padding:0 0.85rem;">IP: ${CUR_IP:-unbekannt}<br>Kanäle: $CH_CNT</div>
</aside>

<main class="main">
  <div class="card">
    <h1>Automatisierter Sendersuchlauf (NIT-Scan)</h1>
    <div id="scan-banner" class="banner" style="display:$([ "$SCAN_RUNNING" -eq 1 ] && echo 'block' || echo 'none');">
      <b>Suchlauf aktiv:</b> <code>tb100_scan</code> läuft gerade im Hintergrund. Bitte warten, bis der Vorgang abgeschlossen ist.
    </div>
    <p class="hint">
      Aktuell gespeichert: <b>$CH_CNT Kan&auml;le</b> in <code>/data/channels.m3u8</code>.<br>
      W&auml;hle die angeschlossenen Satellitenpositionen (DiSEqC A/B). W&auml;hrend des Suchlaufs wird <code>minisatip</code> kurz pausiert und danach automatisch mit der neuen Senderliste wieder gestartet.
    </p>

    <form action="/cgi-bin/scan_run.cgi" method="post">
      <label>DiSEqC Port 1 (Position A / src=1):</label>
      <select name="sat1">$(sat_options "$SAT1")</select>

      <label>DiSEqC Port 2 (Position B / src=2):</label>
      <select name="sat2">$(sat_options "$SAT2")</select>

      <button id="scan-btn" type="submit" $([ "$SCAN_RUNNING" -eq 1 ] && echo 'disabled')>
        $([ "$SCAN_RUNNING" -eq 1 ] && echo 'Suchlauf läuft...' || echo 'Konfiguration speichern & Suchlauf starten')
      </button>
    </form>
  </div>

  <div class="card">
    <div style="display:flex;justify-content:space-between;align-items:center;padding-bottom:0.5rem;border-bottom:1px solid var(--border);">
      <h2>Suchlauf-Protokoll</h2>
      <span id="log-status" class="hint" style="margin:0;">$([ "$SCAN_RUNNING" -eq 1 ] && echo 'Live-Aktualisierung aktiv...' || echo 'Bereit')</span>
    </div>
    <pre id="scan-log">$([ -f /tmp/scan.log ] && cat /tmp/scan.log || echo "Noch kein Suchlauf in dieser Sitzung gestartet.")</pre>
  </div>
</main>

<script>
<script>
var pollTimer = null;

function pollScanLog() {
  fetch('/cgi-bin/scan.cgi?log=1')
    .then(function(res) { return res.text(); })
    .then(function(txt) {
      var nl = txt.indexOf('\n');
      if (nl === -1) return;
      var statusLine = txt.substring(0, nl).trim();
      var logBody = txt.substring(nl + 1);
      var isRunning = (statusLine === 'STATUS=1');

      var pre = document.getElementById('scan-log');
      var wasAtBottom = (pre.scrollHeight - pre.scrollTop - pre.clientHeight) < 30;
      pre.textContent = logBody;
      if (wasAtBottom || isRunning) pre.scrollTop = pre.scrollHeight;

      var banner = document.getElementById('scan-banner');
      var btn = document.getElementById('scan-btn');
      var st = document.getElementById('log-status');

      if (isRunning) {
        banner.style.display = 'block';
        btn.disabled = true;
        btn.textContent = 'Suchlauf läuft...';
        st.textContent = 'Live-Aktualisierung aktiv...';
      } else {
        banner.style.display = 'none';
        btn.disabled = false;
        btn.textContent = 'Konfiguration speichern & Suchlauf starten';
        st.textContent = 'Abgeschlossen / Bereit';
        if (pollTimer) {
          clearInterval(pollTimer);
          pollTimer = null;
        }
      }
    });
}

if ($([ "$SCAN_RUNNING" -eq 1 ] && echo 'true' || echo 'false')) {
  pollTimer = setInterval(pollScanLog, 3000);
}
</script>

</body>
</html>
HTML
