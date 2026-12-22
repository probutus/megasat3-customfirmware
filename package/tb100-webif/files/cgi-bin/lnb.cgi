#!/bin/sh
echo "Content-type: text/html; charset=utf-8"
echo ""

POST_DATA=$(dd bs=1 count="${CONTENT_LENGTH:-0}" 2>/dev/null)
LNB_MODE=$(echo "$POST_DATA" | tr '&' '\n' | sed -n 's/^lnb_mode=//p')

case "$LNB_MODE" in
  minidiseqc|quattro|quad) ;;
  *) LNB_MODE="quad" ;;
esac

mkdir -p /data
cat << CONF > /data/lnb.conf
LNB_MODE="$LNB_MODE"
CONF
sync

cat << HTML
<!DOCTYPE html>
<html lang="de">
<head>
<meta charset="utf-8">
<meta http-equiv="refresh" content="2;url=/cgi-bin/index.cgi">
<title>LNB gespeichert</title>
<style>
  body { font-family: sans-serif; background: #0f172a; color: #f1f5f9; padding: 2rem; }
  .card { max-width: 600px; margin: 0 auto; background: #1e293b; border: 1px solid #334155; padding: 1.5rem; border-radius: 10px; }
  h2 { color: #38bdf8; margin-top: 0; }
</style>
</head>
<body>
<div class="card">
  <h2>LNB-Konfiguration gespeichert</h2>
  <p>Aktiver Modus: <b>$LNB_MODE</b></p>
  <p>Starte <code>minisatip</code> neu und kehre zur&uuml;ck...</p>
</div>
</body>
</html>
HTML

(
  sleep 1
  /etc/init.d/S90minisatip restart
) >/dev/null 2>&1 &
