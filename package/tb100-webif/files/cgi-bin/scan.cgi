#!/bin/sh
echo "Content-type: text/html; charset=utf-8"
echo ""

SAT1="19.2E"
SAT2="13.0E"
SAT3="none"
SAT4="none"
[ -f /data/sat.conf ] && . /data/sat.conf

CH_CNT=0
[ -f /data/lnb.conf ] && . /data/lnb.conf
[ -f /data/channels.m3u8 ] && CH_CNT=$(grep -c '^#EXTINF' /data/channels.m3u8 2>/dev/null)
[ -f /data/lnb.conf ] && . /data/lnb.conf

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
    --bg: #0f172a;
    --sidebar: #111827;
    --card: #1e293b;
    --border: #334155;
    --text: #f1f5f9;
    --muted: #94a3b8;
    --accent: #38bdf8;
    --accent-hover: #0284c7;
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
  label { display: block; margin-top: 0.9rem; font-size: 0.9rem; font-weight: 600; color: #cbd5e1; }
  select {
    width: 100%;
    padding: 0.55rem 0.7rem;
    margin-top: 0.3rem;
    background: var(--input-bg);
    border: 1px solid var(--border);
    border-radius: 6px;
    color: var(--text);
    font-size: 0.95rem;
  }
  .hint { font-size: 0.85rem; color: var(--muted); margin-top: 0.4rem; line-height: 1.45; }
  button {
    margin-top: 1.3rem;
    padding: 0.7rem 1.4rem;
    background: var(--accent);
    color: #0f172a;
    border: none;
    border-radius: 6px;
    cursor: pointer;
    font-size: 0.95rem;
    font-weight: 700;
  }
  button:hover { background: var(--accent-hover); color: #fff; }
  pre {
    background: var(--input-bg);
    border: 1px solid var(--border);
    padding: 1rem;
    border-radius: 6px;
    font-size: 0.83rem;
    color: #cbd5e1;
    max-height: 360px;
    overflow-y: auto;
    white-space: pre-wrap;
  }
  @media (max-width: 720px) {
    body { flex-direction: column; }
    .sidebar { width: 100%; border-right: none; border-bottom: 1px solid var(--border); }
    .main { padding: 1rem; }
  }
</style>
</head>
<body>

<nav class="sidebar">
  <div class="brand">
    Megasat SAT&gt;IP 3
    <span>Custom Linux Firmware</span>
  </div>
  <a class="nav-link" href="/cgi-bin/index.cgi">&#9881; Einstellungen &amp; LNB</a>
  <a class="nav-link" href="/cgi-bin/index.cgi#network">&#127760; Netzwerkkonfiguration</a>
  <a class="nav-link active" href="/cgi-bin/scan.cgi">&#128269; Sendersuchlauf</a>
  <div class="nav-sep"></div>
  <a class="nav-link" href="#" onclick="location.href='http://'+location.hostname+':8080/tv.html'; return false;">&#128250; Live-TV (WebTV)</a>
  <a class="nav-link" href="#" onclick="location.href='http://'+location.hostname+':8080'; return false;">&#128225; minisatip Status (:8080)</a>
  <div class="nav-sep"></div>
  <a class="nav-link" href="/cgi-bin/index.cgi#firmware">&#128190; Firmware-Update</a>
</nav>

<main class="main">
  <div class="card">
    <h1>Automatisierter Sendersuchlauf (NIT-Scan)</h1>
    <p class="hint">
      Aktuell gespeichert: <b>$CH_CNT Kan&auml;le</b> in <code>/data/channels.m3u8</code>.<br>
      W&auml;hle die angeschlossenen Satellitenpositionen (DiSEqC A–D). W&auml;hrend des Suchlaufs wird <code>minisatip</code> kurz pausiert und danach automatisch mit der neuen Senderliste wieder gestartet.
    </p>

    <form action="/cgi-bin/scan_run.cgi" method="post">
      <label>DiSEqC Port 1 (Position A / src=1):</label>
      <select name="sat1">$(sat_options "$SAT1")</select>

      <label>DiSEqC Port 2 (Position B / src=2):</label>
      <select name="sat2">$(sat_options "$SAT2")</select>

      <label>DiSEqC Port 3 (Position C / src=3):</label>
      <select name="sat3">$(sat_options "$SAT3")</select>

      <label>DiSEqC Port 4 (Position D / src=4):</label>
      <select name="sat4">$(sat_options "$SAT4")</select>

      <button type="submit">Konfiguration speichern &amp; Suchlauf starten</button>
    </form>
  </div>

  <div class="card">
    <h2>Letztes Suchlauf-Protokoll</h2>
    <pre>$([ -f /tmp/scan.log ] && cat /tmp/scan.log || echo "Noch kein Suchlauf in dieser Sitzung gestartet.")</pre>
  </div>
</main>

</body>
</html>
HTML
