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

  <div class="card" id="tuners">
    <div style="display:flex;justify-content:space-between;align-items:center;margin-bottom:0.8rem;">
      <h2 style="margin:0;">Tuner-Status (Live)</h2>
      <a href="http://${CUR_IP}:8080" target="_blank" class="hint" style="color:var(--accent);text-decoration:none;">Minisatip WebUI ↗</a>
    </div>
    <div id="tuner-list" class="hint">Lade Tuner-Daten...</div>
  </div>
  <div class="card" id="system">
    <div style="display:flex;justify-content:space-between;align-items:center;margin-bottom:0.6rem;">
      <h2 style="margin:0;">CPU-Auslastung (5 Min.)</h2>
      <span id="cpu-text" class="hint" style="margin:0;color:var(--text);font-weight:600;">Lade...</span>
    </div>
    <canvas id="cpu-chart" width="760" height="140" style="width:100%;height:140px;background:#0f172a;border:1px solid var(--border);border-radius:6px;display:block;"></canvas>
    <div id="sys-meta" class="hint" style="margin-top:0.5rem;">Load Average: – &nbsp;·&nbsp; RAM frei: –</div>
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
<script>
function updateTuners() {
  var container = document.getElementById('tuner-list');
  var url = window.location.protocol + '//' + window.location.hostname + ':8080/state.json';

  fetch(url)
    .then(function(res) {
      if (!res.ok) throw new Error('HTTP ' + res.status);
      return res.json();
    })
    .then(function(data) {
      var count = data.ad_type ? data.ad_type.length : 0;
      var rows = '';

      for (var i = 0; i < count; i++) {
        // Nur physisch vorhandene Tuner anzeigen (ab Index 8 ist ad_type leer/0)
        var type = data.ad_type[i];
        if (!type || type === 0 || type === '') continue;

        var enabled = data.ad_enabled ? data.ad_enabled[i] : 1;
        var sys = data.ad_sys ? data.ad_sys[i] : '-';
        var freq = data.ad_freq ? data.ad_freq[i] : 0;
        var pol = data.ad_pol ? (data.ad_pol[i] === 1 ? 'V' : (data.ad_pol[i] === 2 ? 'H' : '')) : '';
        var str = data.ad_strength ? Math.round((data.ad_strength[i] / 255) * 100) : 0;
        var snr = data.ad_snr ? Math.round((data.ad_snr[i] / 255) * 100) : 0;
        var pids = data.ad_pids ? data.ad_pids[i] : '';

        var isDisabled = enabled === 0 || sys === 'disabled';
        var freqText = freq > 0 ? Math.round(freq / 1000) + ' MHz ' + pol : '–';
        var statusColor = isDisabled ? 'var(--muted)' : 'var(--text)';

        rows += '<tr style="border-bottom:1px solid rgba(51,65,85,0.5);color:' + statusColor + ';">' +
          '<td style="padding:0.45rem;"><b>#' + i + '</b></td>' +
          '<td style="padding:0.45rem;">' + (isDisabled ? 'Deaktiviert' : String(sys).toUpperCase()) + '</td>' +
          '<td style="padding:0.45rem;">' + freqText + '</td>' +
          '<td style="padding:0.45rem;">' + (isDisabled ? '–' : str + '% / ' + snr + '%') + '</td>' +
          '<td style="padding:0.45rem;max-width:180px;overflow:hidden;text-overflow:ellipsis;white-space:nowrap;" title="' + pids + '">' +
          (isDisabled ? '–' : (pids || 'Bereit')) +
          '</td></tr>';
      }

      if (!rows) {
        container.innerHTML = 'Keine aktiven Tuner gefunden.';
        return;
      }

      container.innerHTML = '<table style="width:100%;border-collapse:collapse;font-size:0.88rem;text-align:left;">' +
        '<thead><tr style="border-bottom:1px solid var(--border);color:var(--muted);">' +
        '<th style="padding:0.4rem;">Tuner</th>' +
        '<th style="padding:0.4rem;">System</th>' +
        '<th style="padding:0.4rem;">Frequenz</th>' +
        '<th style="padding:0.4rem;">Signal (STR / SNR)</th>' +
        '<th style="padding:0.4rem;">Streams</th>' +
        '</tr></thead><tbody>' + rows + '</tbody></table>';
    })
    .catch(function(err) {
      container.innerHTML = '<span style="color:var(--danger);">Fehler beim Laden von Port 8080 (' + err.message + '). Läuft minisatip?</span>';
    });
}

updateTuners();
setInterval(updateTuners, 5000);
var cpuHistory = [];
var maxPoints = 60; // 60 Punkte * 5 Sek. = 5 Minuten
var lastTotal = 0;
var lastBusy = 0;

function drawCpuChart() {
  var canvas = document.getElementById('cpu-chart');
  if (!canvas) return;
  var ctx = canvas.getContext('2d');
  var w = canvas.width;
  var h = canvas.height;
  var padLeft = 36;
  var padRight = 10;
  var padTop = 12;
  var padBot = 18;
  var plotW = w - padLeft - padRight;
  var plotH = h - padTop - padBot;

  ctx.clearRect(0, 0, w, h);

  // Horizontale Hilfslinien (0%, 50%, 100%)
  ctx.font = '11px sans-serif';
  ctx.textAlign = 'right';
  ctx.textBaseline = 'middle';
  var levels =[0, 50, 100];
  for (var j = 0; j < levels.length; j++) {
    var val = levels[j];
    var y = padTop + plotH - (val / 100) * plotH;
    ctx.strokeStyle = 'rgba(51, 65, 85, 0.7)';
    ctx.lineWidth = 1;
    ctx.beginPath();
    ctx.moveTo(padLeft, y);
    ctx.lineTo(w - padRight, y);
    ctx.stroke();

    ctx.fillStyle = '#94a3b8';
    ctx.fillText(val + '%', padLeft - 6, y);
  }

  // Zeitachse unten beschriften
  ctx.textAlign = 'left';
  ctx.fillText('-5 Min.', padLeft, h - 7);
  ctx.textAlign = 'right';
  ctx.fillText('Jetzt', w - padRight, h - 7);

  if (cpuHistory.length < 2) return;

  // Fläche unter der Kurve füllen
  ctx.beginPath();
  for (var i = 0; i < cpuHistory.length; i++) {
    var x = padLeft + (i / (maxPoints - 1)) * plotW;
    var yVal = padTop + plotH - (cpuHistory[i] / 100) * plotH;
    if (i === 0) ctx.moveTo(x, yVal);
    else ctx.lineTo(x, yVal);
  }
  var lastX = padLeft + ((cpuHistory.length - 1) / (maxPoints - 1)) * plotW;
  ctx.lineTo(lastX, padTop + plotH);
  ctx.lineTo(padLeft, padTop + plotH);
  ctx.closePath();
  ctx.fillStyle = 'rgba(56, 189, 248, 0.18)';
  ctx.fill();

  // Linie zeichnen
  ctx.beginPath();
  for (var k = 0; k < cpuHistory.length; k++) {
    var lx = padLeft + (k / (maxPoints - 1)) * plotW;
    var ly = padTop + plotH - (cpuHistory[k] / 100) * plotH;
    if (k === 0) ctx.moveTo(lx, ly);
    else ctx.lineTo(lx, ly);
  }
  ctx.strokeStyle = '#38bdf8';
  ctx.lineWidth = 2;
  ctx.stroke();
}

function updateCpu() {
  fetch('/cgi-bin/sysinfo.cgi')
    .then(function(res) {
      if (!res.ok) throw new Error('HTTP ' + res.status);
      return res.json();
    })
    .then(function(d) {
      if (lastTotal > 0 && d.total > lastTotal) {
        var diffTotal = d.total - lastTotal;
        var diffBusy = d.busy - lastBusy;
        var pct = Math.max(0, Math.min(100, Math.round((diffBusy / diffTotal) * 100)));

        cpuHistory.push(pct);
        if (cpuHistory.length > maxPoints) cpuHistory.shift();

        document.getElementById('cpu-text').textContent = pct + ' %';
        drawCpuChart();
      }
      lastTotal = d.total;
      lastBusy = d.busy;

      var memFreeMB = Math.round(d.mem_avail / 1024);
      var memTotMB = Math.round(d.mem_total / 1024);
      document.getElementById('sys-meta').innerHTML =
        'Load Average: <b>' + d.load1 + '</b> (1m) / <b>' + d.load5 + '</b> (5m) &nbsp;·&nbsp; ' +
        'RAM frei: <b>' + memFreeMB + ' / ' + memTotMB + ' MB</b>';
    })
    .catch(function() {
      document.getElementById('cpu-text').textContent = 'Fehler';
    });
}

updateCpu();
setTimeout(updateCpu, 1000); // Nach 1 Sek. ersten Messpunkt berechnen
setInterval(updateCpu, 5000); // Danach alle 5 Sek. aktualisieren
</script>
</body>
</html>
HTML
