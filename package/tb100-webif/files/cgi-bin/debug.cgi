#!/bin/sh
PATH="/sbin:/usr/sbin:/bin:/usr/bin"

# Ajax-Endpunkt für Live-Kernel-Log
if [ "$QUERY_STRING" = "raw=1" ]; then
  echo "Content-type: text/plain; charset=utf-8"
  echo "Cache-Control: no-cache"
  echo ""
  dmesg 2>/dev/null | tail -n 150
  exit 0
fi

# Ringbuffer leeren (POST)
if [ "$REQUEST_METHOD" = "POST" ]; then
  dmesg -c >/dev/null 2>&1
  echo "Status: 302 Found"
  echo "Location: /cgi-bin/debug.cgi"
  echo ""
  exit 0
fi

echo "Content-type: text/html; charset=utf-8"
echo ""

CUR_IP=$(/sbin/ip addr show eth0 2>/dev/null | awk '/inet / {print $2}' | cut -d/ -f1)
CH_CNT=0
[ -f /data/channels.m3u8 ] && CH_CNT=$(grep -c '^#EXTINF' /data/channels.m3u8 2>/dev/null)
UPTIME_STR=$(uptime 2>/dev/null | sed 's/^ *//')

cat << HTML
<!DOCTYPE html>
<html lang="de">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>Megasat SAT>IP Server 3 – Debug</title>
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
  .main { flex: 1; padding: 2rem; max-width: 960px; }
  .card { background: var(--card); border: 1px solid var(--border); border-radius: 10px;
          padding: 1.4rem 1.6rem; margin-bottom: 1.4rem; }
  h2 { margin: 0; font-size: 1.25rem; color: var(--accent); }
  .toolbar { display: flex; gap: 0.6rem; align-items: center; flex-wrap: wrap; margin: 1rem 0 0.8rem 0; }
  input[type=text] { flex: 1; min-width: 180px; padding: 0.5rem 0.7rem; background: var(--input-bg);
    border: 1px solid var(--border); border-radius: 6px; color: var(--text); font-size: 0.88rem; }
  button { padding: 0.5rem 0.95rem; background: var(--accent); color: #0f172a; border: 0;
           border-radius: 6px; font-weight: 700; cursor: pointer; font-size: 0.85rem; }
  button.secondary { background: #334155; color: var(--text); }
  button.danger { background: var(--danger); color: #fff; }
  .hint { font-size: 0.82rem; color: var(--muted); }
  pre { background: var(--input-bg); border: 1px solid var(--border); padding: 0.9rem;
        border-radius: 6px; font-size: 0.8rem; line-height: 1.45; color: #cbd5e1;
        height: 480px; overflow-y: auto; white-space: pre-wrap; word-break: break-all; margin: 0; }
</style>
</head>
<body>
<aside class="sidebar">
  <div class="brand">Megasat SAT>IP 3<span>Admin</span></div>
  <a class="nav-link" href="/cgi-bin/index.cgi">Übersicht</a>
  <a class="nav-link" href="/cgi-bin/lnb.cgi">LNB / Tuner</a>
  <a class="nav-link" href="/cgi-bin/scan.cgi">Sendersuchlauf</a>
  <a class="nav-link" href="/cgi-bin/net.cgi">Netzwerk</a>
  <a class="nav-link" href="/cgi-bin/update.cgi">Firmware</a>
  <a class="nav-link active" href="/cgi-bin/debug.cgi">Debug</a>
  <div class="nav-sep"></div>
  <a class="nav-link" href="http://${CUR_IP}:8080/tv.html" target="_blank">Live-TV (WebTV) ↗</a>
  <div class="nav-sep"></div>
  <div class="hint" style="padding:0 0.85rem;">IP: ${CUR_IP:-unbekannt}<br>Kanäle: $CH_CNT</div>
</aside>

<main class="main">
  <div class="card">
    <div style="display:flex;justify-content:space-between;align-items:center;gap:1rem;flex-wrap:wrap;">
      <h2>Kernel-Meldungen (dmesg)</h2>
      <span id="dbg-status" class="hint">Live-Aktualisierung (3s)...</span>
    </div>
    <div class="hint" style="margin-top:0.35rem;">System: <code>$UPTIME_STR</code></div>

    <div class="toolbar">
      <input type="text" id="filter-input" placeholder="Filter (z. B. mxl, dvb, eth0, error)..." oninput="renderLog()">
      <button type="button" class="secondary" id="pause-btn" onclick="togglePause()">Pause</button>
      <form method="POST" action="/cgi-bin/debug.cgi" style="margin:0;">
        <button type="submit" class="danger">Log leeren</button>
      </form>
    </div>

    <pre id="dmesg-out">Lade Kernel-Log...</pre>
  </div>
</main>

<script>
var rawLog = '';
var paused = false;

function togglePause() {
  paused = !paused;
  var btn = document.getElementById('pause-btn');
  var st = document.getElementById('dbg-status');
  btn.textContent = paused ? 'Fortsetzen' : 'Pause';
  st.textContent = paused ? 'Pausiert' : 'Live-Aktualisierung (3s)...';
}

function renderLog() {
  var pre = document.getElementById('dmesg-out');
  var q = document.getElementById('filter-input').value.toLowerCase();
  var wasAtBottom = (pre.scrollHeight - pre.scrollTop - pre.clientHeight) < 35;

  if (!q) {
    pre.textContent = rawLog || 'Keine Meldungen vorhanden.';
  } else {
    var lines = rawLog.split('\n');
    var filtered = [];
    for (var i = 0; i < lines.length; i++) {
      if (lines[i].toLowerCase().indexOf(q) !== -1) {
        filtered.push(lines[i]);
      }
    }
    pre.textContent = filtered.length > 0 ? filtered.join('\n') : 'Keine Treffer für "' + q + '".';
  }

  if (wasAtBottom && !paused) {
    pre.scrollTop = pre.scrollHeight;
  }
}

function fetchDmesg() {
  if (paused) return;
  fetch('/cgi-bin/debug.cgi?raw=1')
    .then(function(res) {
      if (!res.ok) throw new Error('HTTP ' + res.status);
      return res.text();
    })
    .then(function(txt) {
      rawLog = txt;
      renderLog();
    })
    .catch(function(err) {
      document.getElementById('dbg-status').textContent = 'Fehler: ' + err.message;
    });
}

fetchDmesg();
setInterval(fetchDmesg, 3000);
</script>
</body>
</html>
HTML
