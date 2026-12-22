#!/bin/sh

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
PART_LIST=$(/usr/sbin/fw_tool list 2>&1)

cat << EOF
<!DOCTYPE html>
<html lang="de">
<head>
<meta charset="utf-8">
<title>Megasat Firmware-Update</title>
<style>
  body { font-family: system-ui, sans-serif; background: #121418; color: #e6e8ec; max-width: 680px; margin: 30px auto; padding: 0 16px; }
  .card { background: #1a1d24; border: 1px solid #2c313c; border-radius: 8px; padding: 20px; }
  h2 { color: #4da3ff; margin-top: 0; }
  pre { background: #0b0d10; padding: 12px; border-radius: 6px; border: 1px solid #232730; font-size: 13px; max-height: 220px; overflow-y: auto; }
  input[type=file] { margin: 14px 0; display: block; color: #ccc; }
  button { background: #1f6feb; color: #fff; border: none; padding: 10px 18px; border-radius: 6px; font-size: 14px; cursor: pointer; font-weight: 600; margin-right: 8px; }
  button.confirm { background: #238636; }
  button.confirm:hover { background: #2ea043; }
  button.cancel { background: #da3633; }
  button.cancel:hover { background: #f85149; }
  button:disabled { background: #383e4c; cursor: not-allowed; }
  .bar-wrap { width: 100%; height: 22px; background: #0b0d10; border-radius: 6px; border: 1px solid #2c313c; overflow: hidden; margin: 14px 0 8px; }
  .bar { height: 100%; width: 0%; background: linear-gradient(90deg, #1f6feb, #3fb950); transition: width 0.2s; }
  #phase { font-weight: 600; color: #58a6ff; margin-top: 12px; }
  .info-box { background: #161b22; border: 1px solid #30363d; border-radius: 6px; padding: 14px; margin-top: 14px; }
  .info-box table { width: 100%; border-collapse: collapse; font-size: 14px; }
  .info-box td { padding: 5px 4px; border-bottom: 1px solid #21262d; }
  .info-box td:first-child { color: #8b949e; width: 40%; }
</style>
</head>
<body>
<div class="card">
  <h2>Megasat Firmware-Update</h2>
  <pre>$PART_LIST</pre>
  <input type="file" id="fwFile">
  <button id="btnCheck" onclick="checkImage()">1. Image hochladen &amp; prüfen</button>

  <div id="confirmBox" class="info-box" style="display:none;">
    <h3 style="margin-top:0;color:#3fb950;">Image-Prüfung erfolgreich</h3>
    <table>
      <tr><td>Image-Name (Header):</td><td id="infoName"></td></tr>
      <tr><td>Dateigröße:</td><td id="infoSize"></td></tr>
      <tr><td>Aktive Partition:</td><td id="infoActive"></td></tr>
      <tr><td>Ziel-Partition:</td><td><strong id="infoTarget" style="color:#f0883e;"></strong></td></tr>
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
  <p style="margin-top:16px;"><a href="/" style="color:#58a6ff;text-decoration:none;">&larr; Zurück zur Übersicht</a></p>
</div>

<script>
function setProgress(label, pct) {
  document.getElementById('phase').style.color = '#58a6ff';
  document.getElementById('phase').textContent = label + ' (' + pct + '%)';
  document.getElementById('bar').style.width = pct + '%';
}

function appendLog(line) {
  const el = document.getElementById('log');
  el.textContent += line + '\n';
  el.scrollTop = el.scrollHeight;
}

function parseStream(xhr, lastIdxRef) {
  const chunk = xhr.responseText.substring(lastIdxRef.val);
  lastIdxRef.val = xhr.responseText.length;
  chunk.split('\n').forEach(line => {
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
      const parts = line.substring(6).split('|');
      document.getElementById('infoName').textContent = parts[0];
      document.getElementById('infoSize').textContent = (parseInt(parts[1], 10) / 1048576).toFixed(2) + ' MB (' + parts[1] + ' Bytes)';
      document.getElementById('infoActive').textContent = parts[2];
      document.getElementById('infoTarget').textContent = parts[3];
      document.getElementById('progBox').style.display = 'none';
      document.getElementById('confirmBox').style.display = 'block';
    } else if (line.startsWith('DONE:')) {
      setProgress('Update abgeschlossen! Neustart läuft...', 100);
      appendLog('Aktivierte Partition: ' + line.split(':')[1] + ' -> Reboot in 3s...');
      setTimeout(() => { window.location.href = '/'; }, 35000);
    } else if (line.startsWith('ERROR:')) {
      document.getElementById('phase').style.color = '#f85149';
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
  const fileInput = document.getElementById('fwFile');
  if (!fileInput.files.length) return alert('Bitte zuerst eine uImage-Datei auswählen.');

  document.getElementById('btnCheck').disabled = true;
  fileInput.disabled = true;
  document.getElementById('confirmBox').style.display = 'none';
  document.getElementById('progBox').style.display = 'block';
  document.getElementById('log').textContent = '';

  const formData = new FormData();
  formData.append('fw', fileInput.files[0]);

  const xhr = new XMLHttpRequest();
  const lastIdxRef = { val: 0 };

  xhr.upload.onprogress = function(e) {
    if (e.lengthComputable) {
      setProgress('Upload zur Box', Math.round((e.loaded / e.total) * 100));
    }
  };
  xhr.onprogress = () => parseStream(xhr, lastIdxRef);
  xhr.onload = () => parseStream(xhr, lastIdxRef);
  xhr.open('POST', '/cgi-bin/update.cgi', true);
  xhr.send(formData);
}

function confirmFlash() {
  document.getElementById('btnFlash').disabled = true;
  document.getElementById('btnCancel').disabled = true;
  document.getElementById('progBox').style.display = 'block';
  setProgress('Starte Flash-Vorgang', 0);

  const xhr = new XMLHttpRequest();
  const lastIdxRef = { val: 0 };
  xhr.onprogress = () => parseStream(xhr, lastIdxRef);
  xhr.onload = () => parseStream(xhr, lastIdxRef);
  xhr.open('POST', '/cgi-bin/update_flash.cgi', true);
  xhr.send();
}

function cancelFlash() {
  const xhr = new XMLHttpRequest();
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

