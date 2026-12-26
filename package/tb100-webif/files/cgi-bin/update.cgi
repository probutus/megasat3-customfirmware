#!/bin/sh
PATH="/sbin:/usr/sbin:/bin:/usr/bin"

TMP_RAW="/tmp/fw_upload.raw"
TMP_IMG="/tmp/uImage_new.bin"

if [ "$REQUEST_METHOD" = "POST" ]; then
  echo "Content-Type: text/plain; charset=utf-8"
  echo "Cache-Control: no-cache"
  echo ""

  # RAM freimachen für Upload
  /etc/init.d/S90minisatip stop >/dev/null 2>&1
  rm -f "$TMP_RAW" "$TMP_IMG"

  echo "PROGRESS:crc:20"
  cat > "$TMP_RAW"

  CR=$(printf '\r')
  HDR_BYTES=$(awk -v cr="$CR" '{ total += length($0) + 1; if ($0 == cr || $0 == "") { print total; exit } }' "$TMP_RAW")
  B_LEN=$(head -n 1 "$TMP_RAW" | wc -c)
  TOTAL=$(wc -c < "$TMP_RAW")
  DATA_LEN=$((TOTAL - HDR_BYTES - B_LEN - 4))

  if [ "$DATA_LEN" -le 0 ]; then
    echo "ERROR:Ungültiger Upload-Stream!"
    rm -f "$TMP_RAW"
    exit 1
  fi

  tail -c +$((HDR_BYTES + 1)) "$TMP_RAW" | head -c "$DATA_LEN" > "$TMP_IMG"
  rm -f "$TMP_RAW"

  echo "PROGRESS:crc:60"
  MAGIC=$(hexdump -n 4 -e '4/1 "%02x"' "$TMP_IMG")
  if [ "$MAGIC" != "27051956" ]; then
    echo "ERROR:Ungültige Image-Datei (Magic: 0x$MAGIC, erwartet: 0x27051956)!"
    rm -f "$TMP_IMG"
    exit 1
  fi

  SIZE=$(wc -c < "$TMP_IMG")
  if [ "$SIZE" -lt 2000000 ] || [ "$SIZE" -gt 12582912 ]; then
    echo "ERROR:Ungültige Dateigröße ($SIZE Bytes)!"
    rm -f "$TMP_IMG"
    exit 1
  fi

  IMG_NAME=$(dd if="$TMP_IMG" bs=1 skip=32 count=32 2>/dev/null | tr -d '\000\r\n')
  PART_LIST=$(/usr/sbin/fw_tool list 2>&1)
  ACTIVE_PART=$(echo "$PART_LIST" | awk '/uImage/ && /\(2\)/ {print $2}')
  TARGET_PART=$(echo "$PART_LIST" | awk '/uImage/ && !/\(2\)/ {print $2; exit}')
  [ -z "$TARGET_PART" ] && TARGET_PART="uImage0"

  echo "PROGRESS:crc:100"
  echo "READY:${IMG_NAME:-unbekannt}|${SIZE}|${ACTIVE_PART:-unbekannt}|${TARGET_PART}"
  exit 0
fi

# GET-Ansicht
echo "Content-Type: text/html; charset=utf-8"
echo ""

CUR_IP=$(/sbin/ip addr show eth0 2>/dev/null | awk '/inet / {print $2}' | cut -d/ -f1)
CH_CNT=0
[ -f /data/channels.m3u8 ] && CH_CNT=$(grep -c '^#EXTINF' /data/channels.m3u8 2>/dev/null)
PART_LIST=$(/usr/sbin/fw_tool list 2>&1)

cat << HTML
<!DOCTYPE html>
<html lang="de">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>Megasat SAT>IP Server 3 – Firmware</title>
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
  h2 { color: var(--accent); margin: 0 0 1rem 0; font-size: 1.25rem; }
  pre { background: var(--input-bg); padding: 0.85rem; border-radius: 6px; border: 1px solid var(--border);
        font-size: 0.82rem; max-height: 220px; overflow-y: auto; }
  input[type=file] { margin: 14px 0; display: block; color: var(--text); }
  button { background: var(--accent); color: #0f172a; border: none; padding: 0.65rem 1.3rem;
           border-radius: 6px; font-size: 0.92rem; cursor: pointer; font-weight: 700; margin-right: 8px; }
  button.confirm { background: #22c55e; color: #0f172a; }
  button.confirm:hover { background: #16a34a; color: #fff; }
  button.cancel { background: var(--danger); color: #fff; }
  button.cancel:hover { background: #dc2626; }
  button:disabled { background: #334155; color: var(--muted); cursor: not-allowed; }
  .bar-wrap { width: 100%; height: 22px; background: var(--input-bg); border-radius: 6px;
              border: 1px solid var(--border); overflow: hidden; margin: 14px 0 8px; }
  .bar { height: 100%; width: 0%; background: linear-gradient(90deg, var(--accent), #22c55e); transition: width 0.2s; }
  #phase { font-weight: 600; color: var(--accent); margin-top: 12px; }
  .info-box { background: var(--input-bg); border: 1px solid var(--border); border-radius: 6px; padding: 14px; margin-top: 14px; }
  .info-box table { width: 100%; border-collapse: collapse; font-size: 0.9rem; }
  .info-box td { padding: 6px 4px; border-bottom: 1px solid var(--border); }
  .info-box td:first-child { color: var(--muted); width: 40%; }
  .hint { font-size: 0.82rem; color: var(--muted); margin-top: 0.4rem; }
</style>
</head>
<body>
<aside class="sidebar">
  <div class="brand">Megasat SAT>IP 3<span>Admin</span></div>
  <a class="nav-link" href="/cgi-bin/index.cgi">Übersicht</a>
  <a class="nav-link" href="/cgi-bin/lnb.cgi">LNB / Tuner</a>
  <a class="nav-link" href="/cgi-bin/scan.cgi">Sendersuchlauf</a>
  <a class="nav-link" href="/cgi-bin/net.cgi">Netzwerk</a>
  <a class="nav-link active" href="/cgi-bin/update.cgi">Firmware</a>
  <a class="nav-link" href="/cgi-bin/debug.cgi">Debug</a>
  <div class="nav-sep"></div>
  <a class="nav-link" href="http://${CUR_IP}:8080/tv.html" target="_blank">Live-TV (WebTV) ↗</a>
  <div class="nav-sep"></div>
  <div class="hint" style="padding:0 0.85rem;">IP: ${CUR_IP:-unbekannt}<br>Kanäle: $CH_CNT</div>
</aside>

<main class="main">
<div class="card">
  <h2>Firmware-Update (A/B Dual-Boot)</h2>
  <pre>$PART_LIST</pre>
  <input type="file" id="fwFile">
  <button id="btnCheck" onclick="checkImage()">1. Image hochladen &amp; prüfen</button>

  <div id="confirmBox" class="info-box" style="display:none;">
    <h3 style="margin-top:0;color:#22c55e;">Image-Prüfung erfolgreich</h3>
    <table>
      <tr><td>Image-Name (Header):</td><td id="infoName"></td></tr>
      <tr><td>Dateigröße:</td><td id="infoSize"></td></tr>
      <tr><td>Aktive Partition:</td><td id="infoActive"></td></tr>
      <tr><td>Ziel-Partition:</td><td><strong id="infoTarget" style="color:#f59e0b;"></strong></td></tr>
    </table>
    <div style="margin-top:14px;">
      <button id="btnFlash" class="confirm" onclick="confirmFlash()">2. Jetzt flashen &amp; aktivieren</button>
      <button id="btnCancel" class="cancel" onclick="cancelFlash()">Abbrechen</button>
    </div>
  </div>

  <div id="progBox" style="display:none;">
    <div id="phase">Bereit...</div>
    <div class="bar-wrap"><div class="bar" id="bar"></div></div>
    <pre id="log"></pre>
  </div>
</div>
</main>
HTML

cat << 'EOF'
<script>
function setProgress(label, pct) {
  document.getElementById('phase').style.color = '#38bdf8';
  document.getElementById('phase').textContent = label + ' (' + pct + '%)';
  document.getElementById('bar').style.width = pct + '%';
}

function appendLog(line) {
  var el = document.getElementById('log');
  el.textContent += line + '\n';
  el.scrollTop = el.scrollHeight;
}

function parseStream(xhr, lastIdxRef) {
  var chunk = xhr.responseText.substring(lastIdxRef.val);
  lastIdxRef.val = xhr.responseText.length;
  chunk.split('\n').forEach(function(line) {
    line = line.trim();
    if (!line) return;
    if (line.startsWith('PROGRESS:crc:')) {
      setProgress('Prüfe Image-Header & Magic', line.split(':')[2]);
    } else if (line.startsWith('PROGRESS:erase:')) {
      setProgress('Lösche Flash-Partition', line.split(':')[2]);
    } else if (line.startsWith('PROGRESS:write:')) {
      setProgress('Schreibe Image in Flash', line.split(':')[2]);
    } else if (line.startsWith('PROGRESS:verify:')) {
      setProgress('Verifiziere Flash-Inhalt', line.split(':')[2]);
    } else if (line.startsWith('READY:')) {
      var parts = line.substring(6).split('|');
      document.getElementById('infoName').textContent = parts[0];
      document.getElementById('infoSize').textContent = (parseInt(parts[1], 10) / 1048576).toFixed(2) + ' MB (' + parts[1] + ' Bytes)';
      document.getElementById('infoActive').textContent = parts[2];
      document.getElementById('infoTarget').textContent = parts[3];
      document.getElementById('progBox').style.display = 'none';
      document.getElementById('confirmBox').style.display = 'block';
    } else if (line.startsWith('DONE:')) {
      setProgress('Update abgeschlossen! Neustart läuft...', 100);
      appendLog('Aktivierte Partition: ' + line.split(':')[1] + ' -> Reboot in 3s...');
      setTimeout(function() { window.location.href = '/'; }, 35000);
    } else if (line.startsWith('ERROR:')) {
      document.getElementById('phase').style.color = '#ef4444';
      document.getElementById('phase').textContent = line.substring(6);
      appendLog(line);
      document.getElementById('btnCheck').disabled = false;
      document.getElementById('fwFile').disabled = false;
    } else {
      appendLog(line);
    }
  });
}

function checkImage() {
  var fileInput = document.getElementById('fwFile');
  if (!fileInput.files.length) return alert('Bitte zuerst eine uImage-Datei auswählen.');

  document.getElementById('btnCheck').disabled = true;
  fileInput.disabled = true;
  document.getElementById('confirmBox').style.display = 'none';
  document.getElementById('progBox').style.display = 'block';
  document.getElementById('log').textContent = '';

  var formData = new FormData();
  formData.append('fw', fileInput.files[0]);

  var xhr = new XMLHttpRequest();
  var lastIdxRef = { val: 0 };

  xhr.upload.onprogress = function(e) {
    if (e.lengthComputable) {
      setProgress('Upload zur Box', Math.round((e.loaded / e.total) * 100));
    }
  };
  xhr.onprogress = function() { parseStream(xhr, lastIdxRef); };
  xhr.onload = function() { parseStream(xhr, lastIdxRef); };
  xhr.open('POST', '/cgi-bin/update.cgi', true);
  xhr.send(formData);
}

function confirmFlash() {
  document.getElementById('btnFlash').disabled = true;
  document.getElementById('btnCancel').disabled = true;
  document.getElementById('progBox').style.display = 'block';
  setProgress('Starte Flash-Vorgang', 0);

  var xhr = new XMLHttpRequest();
  var lastIdxRef = { val: 0 };
  xhr.onprogress = function() { parseStream(xhr, lastIdxRef); };
  xhr.onload = function() { parseStream(xhr, lastIdxRef); };
  xhr.open('POST', '/cgi-bin/update_flash.cgi', true);
  xhr.send();
}

function cancelFlash() {
  var xhr = new XMLHttpRequest();
  xhr.onload = function() {
    document.getElementById('confirmBox').style.display = 'none';
    document.getElementById('progBox').style.display = 'none';
    document.getElementById('btnCheck').disabled = false;
    document.getElementById('fwFile').disabled = false;
    document.getElementById('fwFile').value = '';
  };
  xhr.open('POST', '/cgi-bin/update_cancel.cgi', true);
  xhr.send();
}
</script>
</body>
</html>
EOF
