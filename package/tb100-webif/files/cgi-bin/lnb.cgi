#!/bin/sh
PATH="/sbin:/usr/sbin:/bin:/usr/bin"

LNB_MODE="single"
DEFAULT_TUNER=0
ACTIVE_PORTS=0
VOLTAGE_BOOST=1
RF1_ROLE="HL"; RF1_SAT="A"
RF2_ROLE="VL"; RF2_SAT="A"
RF3_ROLE="HH"; RF3_SAT="A"
RF4_ROLE="VH"; RF4_SAT="A"
SAT_A="19.2E"
SAT_B="13.0E"
[ -f /data/lnb.conf ] && . /data/lnb.conf

if [ "${REQUEST_METHOD:-GET}" = "POST" ] && [ -n "$CONTENT_LENGTH" ] && [ "$CONTENT_LENGTH" -gt 0 ]; then
  POST_DATA=$(dd bs=1 count="$CONTENT_LENGTH" 2>/dev/null)
  get() { echo "$POST_DATA" | tr '&' '\n' | sed -n "s/^$1=//p"; }

  LNB_MODE=$(get lnb_mode)
  DEFAULT_TUNER=$(get default_tuner)
  ACTIVE_PORTS=$(get active_ports)
  VOLTAGE_BOOST=$(get voltage_boost)
  RF1_ROLE=$(get rf1_role); RF1_SAT=$(get rf1_sat)
  RF2_ROLE=$(get rf2_role); RF2_SAT=$(get rf2_sat)
  RF3_ROLE=$(get rf3_role); RF3_SAT=$(get rf3_sat)
  RF4_ROLE=$(get rf4_role); RF4_SAT=$(get rf4_sat)
  SAT_A=$(get sat_a)
  SAT_B=$(get sat_b)

  case "$LNB_MODE" in
    minidiseqc|quattro|quad|single) ;;
    *) LNB_MODE="single" ;;
  esac
  DEFAULT_TUNER=${DEFAULT_TUNER:-0}
  VOLTAGE_BOOST=${VOLTAGE_BOOST:-1}

  AP=0
  case "$LNB_MODE" in
    single)
      ACTIVE_PORTS=$((1 << DEFAULT_TUNER))
      ;;
    quad)
      echo "$POST_DATA" | grep -q 'qport0=on' && AP=$((AP|1))
      echo "$POST_DATA" | grep -q 'qport1=on' && AP=$((AP|2))
      echo "$POST_DATA" | grep -q 'qport2=on' && AP=$((AP|4))
      echo "$POST_DATA" | grep -q 'qport3=on' && AP=$((AP|8))
      ACTIVE_PORTS=$AP
      ;;
    minidiseqc)
      echo "$POST_DATA" | grep -q 'port0=on' && AP=$((AP|1))
      echo "$POST_DATA" | grep -q 'port1=on' && AP=$((AP|2))
      echo "$POST_DATA" | grep -q 'port2=on' && AP=$((AP|4))
      echo "$POST_DATA" | grep -q 'port3=on' && AP=$((AP|8))
      ACTIVE_PORTS=$AP
      ;;
  esac
  ACTIVE_PORTS=${ACTIVE_PORTS:-0}

  if [ "$ACTIVE_PORTS" -gt 0 ] 2>/dev/null; then
    if [ $((ACTIVE_PORTS & (1 << DEFAULT_TUNER))) -eq 0 ]; then
      for p in 0 1 2 3; do
        if [ $((ACTIVE_PORTS & (1 << p))) -ne 0 ]; then
          DEFAULT_TUNER=$p
          break
        fi
      done
    fi
  fi

  RF1_ROLE=${RF1_ROLE:-HL}; RF1_SAT=${RF1_SAT:-A}
  RF2_ROLE=${RF2_ROLE:-VL}; RF2_SAT=${RF2_SAT:-A}
  RF3_ROLE=${RF3_ROLE:-HH}; RF3_SAT=${RF3_SAT:-A}
  RF4_ROLE=${RF4_ROLE:-VH}; RF4_SAT=${RF4_SAT:-A}
  SAT_A=${SAT_A:-19.2E}
  SAT_B=${SAT_B:-13.0E}

  mkdir -p /data
  cat > /data/lnb.conf << CONF
LNB_MODE="$LNB_MODE"
DEFAULT_TUNER=$DEFAULT_TUNER
ACTIVE_PORTS=$ACTIVE_PORTS
VOLTAGE_BOOST=$VOLTAGE_BOOST
RF1_ROLE="$RF1_ROLE"
RF1_SAT="$RF1_SAT"
RF2_ROLE="$RF2_ROLE"
RF2_SAT="$RF2_SAT"
RF3_ROLE="$RF3_ROLE"
RF3_SAT="$RF3_SAT"
RF4_ROLE="$RF4_ROLE"
RF4_SAT="$RF4_SAT"
SAT_A="$SAT_A"
SAT_B="$SAT_B"
CONF
  sync

  echo "Status: 302 Found"
  echo "Location: /cgi-bin/lnb.cgi?saved=1"
  echo ""
  ( sleep 1; /etc/init.d/S90minisatip restart >/dev/null 2>&1 ) &
  exit 0
fi

echo "Content-type: text/html; charset=utf-8"
echo ""

CUR_IP=$(/sbin/ip addr show eth0 2>/dev/null | awk '/inet / {print $2}' | cut -d/ -f1)
CH_CNT=0
[ -f /data/channels.m3u8 ] && CH_CNT=$(grep -c '^#EXTINF' /data/channels.m3u8 2>/dev/null)

sel() { [ "$1" = "$2" ] && echo "selected"; }
chk() { local bit=$1; [ $((ACTIVE_PORTS & bit)) -ne 0 ] && echo "checked"; }
cat << HTMLHEAD
<!DOCTYPE html>
<html lang="de">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>Megasat SAT>IP Server 3 – LNB / Tuner</title>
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
  h2, h3 { color: var(--accent); margin-top: 0; }
  h2 { font-size: 1.25rem; margin-bottom: 1rem; }
  label { display: block; margin: 0.85rem 0 0.25rem; font-size: 0.88rem; color: var(--muted); }
  select, input[type=number] { width: 100%; padding: 0.55rem 0.7rem; background: var(--input-bg);
    border: 1px solid var(--border); border-radius: 6px; color: var(--text); }
  .row { display: flex; gap: 0.8rem; flex-wrap: wrap; }
  .row > * { flex: 1; min-width: 140px; }
  button { margin-top: 1.4rem; padding: 0.65rem 1.3rem; background: var(--accent); color: #0f172a;
    border: 0; border-radius: 6px; font-weight: 700; cursor: pointer; }
  .hint { font-size: 0.82rem; color: var(--muted); margin-top: 0.4rem; }
  .ports label { display: flex; align-items: center; gap: 0.5rem; margin: 0.4rem 0; font-size: 0.95rem; color: var(--text); }
  .section { display: none; margin-top: 1.2rem; }
</style>
</head>
<body>
<aside class="sidebar">
  <div class="brand">Megasat SAT>IP 3<span>Admin</span></div>
  <a class="nav-link" href="/cgi-bin/index.cgi">Übersicht</a>
  <a class="nav-link active" href="/cgi-bin/lnb.cgi">LNB / Tuner</a>
  <a class="nav-link" href="/cgi-bin/scan.cgi">Sendersuchlauf</a>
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
<h2>LNB / Tuner Konfiguration</h2>
<div id="saved-banner" style="background:#166534;color:#fff;padding:0.6rem 1rem;border-radius:8px;margin-bottom:1rem;display:none">
  Konfiguration gespeichert. minisatip wird neu gestartet.
</div>
<script>
if (location.search.indexOf("saved=1") >= 0) {
  var b = document.getElementById("saved-banner");
  if (b) b.style.display = "block";
}
</script>
<form method="POST" action="/cgi-bin/lnb.cgi" id="f">
HTMLHEAD

cat << HTML
<label>Modus</label>
<select name="lnb_mode" id="mode" onchange="showSection()">
  <option value="single" $(sel "$LNB_MODE" single)>Single / Universal (1 Kabel)</option>
  <option value="quad" $(sel "$LNB_MODE" quad)>Quad (mehrere Kabel)</option>
  <option value="minidiseqc" $(sel "$LNB_MODE" minidiseqc)>Mini-DiSEqC (Sat A/B)</option>
  <option value="quattro" $(sel "$LNB_MODE" quattro)>Quattro</option>
</select>

<label>Voltage Boost (+1 V)</label>
<select name="voltage_boost">
  <option value="1" $(sel "$VOLTAGE_BOOST" 1)>An</option>
  <option value="0" $(sel "$VOLTAGE_BOOST" 0)>Aus</option>
</select>

<div id="sec-single" class="section">
  <h3>Single / Universal LNB</h3>
  <label>Angeschlossener Port</label>
  <select name="default_tuner">
    <option value="0" $(sel "$DEFAULT_TUNER" 0)>RFIN4 (Tuner 0)</option>
    <option value="1" $(sel "$DEFAULT_TUNER" 1)>RFIN3 (Tuner 1)</option>
    <option value="2" $(sel "$DEFAULT_TUNER" 2)>RFIN2 (Tuner 2)</option>
    <option value="3" $(sel "$DEFAULT_TUNER" 3)>RFIN1 (Tuner 3)</option>
  </select>
  <div class="hint">Nutzt ausschließlich diesen Eingang (ohne Tone-Burst).</div>
</div>

<div id="sec-quad" class="section">
  <h3>Quad LNB (unabhängige Leitungen)</h3>
  <label style="margin-top:0.5rem">Belegte Kanäle</label>
  <div class="ports">
    <label><input type="checkbox" name="qport0" $(chk 1)> RFIN4 (Tuner 0)</label>
    <label><input type="checkbox" name="qport1" $(chk 2)> RFIN3 (Tuner 1)</label>
    <label><input type="checkbox" name="qport2" $(chk 4)> RFIN2 (Tuner 2)</label>
    <label><input type="checkbox" name="qport3" $(chk 8)> RFIN1 (Tuner 3)</label>
  </div>
  <div class="hint">Jeder belegte Port schaltet Polarisation &amp; Band unabhängig (ohne Tone-Burst).</div>
</div>

<div id="sec-mini" class="section">
  <h3>Mini-DiSEqC</h3>
  <div class="row">
    <div>
      <label>Sat A</label>
      <select name="sat_a">
        <option value="19.2E" $(sel "$SAT_A" 19.2E)>Astra 19.2°E</option>
        <option value="13.0E" $(sel "$SAT_A" 13.0E)>Hotbird 13.0°E</option>
        <option value="28.2E" $(sel "$SAT_A" 28.2E)>Astra 28.2°E</option>
        <option value="23.5E" $(sel "$SAT_A" 23.5E)>Astra 23.5°E</option>
      </select>
    </div>
    <div>
      <label>Sat B</label>
      <select name="sat_b">
        <option value="13.0E" $(sel "$SAT_B" 13.0E)>Hotbird 13.0°E</option>
        <option value="19.2E" $(sel "$SAT_B" 19.2E)>Astra 19.2°E</option>
        <option value="28.2E" $(sel "$SAT_B" 28.2E)>Astra 28.2°E</option>
        <option value="9.0E" $(sel "$SAT_B" 9.0E)>Eutelsat 9°E</option>
      </select>
    </div>
  </div>
  <label style="margin-top:1rem">Belegte Kanäle</label>
  <div class="ports">
    <label><input type="checkbox" name="port0" $(chk 1)> RFIN4 (Tuner 0)</label>
    <label><input type="checkbox" name="port1" $(chk 2)> RFIN3 (Tuner 1)</label>
    <label><input type="checkbox" name="port2" $(chk 4)> RFIN2 (Tuner 2)</label>
    <label><input type="checkbox" name="port3" $(chk 8)> RFIN1 (Tuner 3)</label>
  </div>
</div>

<div id="sec-quattro" class="section">
  <h3>Quattro-Bänder</h3>
HTML

for i in 1 2 3 4; do
  eval role=\$RF${i}_ROLE
  eval sat=\$RF${i}_SAT
  cat << HTML
  <div class="row">
    <div>
      <label>RF$i Rolle</label>
      <select name="rf${i}_role">
        <option value="HH" $(sel "$role" HH)>HH</option>
        <option value="VH" $(sel "$role" VH)>VH</option>
        <option value="HL" $(sel "$role" HL)>HL</option>
        <option value="VL" $(sel "$role" VL)>VL</option>
        <option value="none" $(sel "$role" none)>none</option>
      </select>
    </div>
    <div>
      <label>RF$i Sat</label>
      <select name="rf${i}_sat">
        <option value="A" $(sel "$sat" A)>Sat A</option>
        <option value="B" $(sel "$sat" B)>Sat B</option>
      </select>
    </div>
  </div>
HTML
done

cat << 'HTMLFOOT'
</div>

<button type="submit">Speichern & minisatip neu starten</button>
</form>
</div>
</main>

<script>
function showSection() {
  var m = document.getElementById('mode').value;
  var sections = {
    'single':     document.getElementById('sec-single'),
    'quad':       document.getElementById('sec-quad'),
    'minidiseqc': document.getElementById('sec-mini'),
    'quattro':    document.getElementById('sec-quattro')
  };

  for (var key in sections) {
    var active = (m === key);
    sections[key].style.display = active ? 'block' : 'none';
    var inputs = sections[key].querySelectorAll('input, select');
    for (var i = 0; i < inputs.length; i++) {
      inputs[i].disabled = !active;
    }
  }
}
showSection();
</script>
</body></html>
HTMLFOOT
