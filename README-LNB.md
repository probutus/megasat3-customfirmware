# Megasat SAT>IP Server 3 – LNB-Konfiguration & Signalmatrix

Dieses Dokument beschreibt die Sysfs-Schnittstelle `/sys/lnb_conf/*` sowie die dreistufige Signal- und Ausgangsmatrix zwischen den RF-Eingängen, dem **MaxLinear MxL584** und den Linux-DVB-Adaptern des **Abilis TB100**.

> **Wichtig:** Nach manuellen Änderungen in `/sys/lnb_conf/` muss `minisatip` mit den passenden Flags (`-e` / `-d`) neu gestartet werden (`/etc/init.d/S90minisatip restart`).

---

## 1. Sysfs-Parameter (`/sys/lnb_conf/*`)

| Datei | Werte | Beschreibung |
| :--- | :---: | :--- |
| `mode` | `0`–`3` | LNB-Betriebsmodus (`0`=Quattro, `1`=Quad, `2`=Single/Mini-DiSEqC, `3`=Aus) |
| `rfin0`..`rfin3` | `0`–`19` | Ebenen-/Sat-Maske pro Eingang (nur relevant in `mode=0`) |
| `voltage_boost` | `0` / `1` | +1 V Spannungsanhebung (`0` = 13/18 V, `1` = 14/19 V) |
| `default_tuner` | `0`–`3` | Standard-Tuner (`0` = `RFIN4`, `3` = `RFIN1`) |
| `active_ports` | `0`–`15` | Bitmaske der physisch angeschlossenen HF-Eingänge |
| `diseqc_only` | `0` / `1` | Debug-Flag (`0` = Standard) |

---

## 2. Gehäuse-Buchsen ↔ Tuner ↔ Sysfs

Die vier F-Buchsen auf der Rückseite sind intern gespiegelt auf die Tuner `0` bis `3` verdrahtet:

| Gehäuse-Buchse | Tuner | Sysfs-Datei | A8297 Chip / Kanal | Port-Bit (`active_ports`) |
| :--- | :---: | :--- | :---: | :---: |
| **RFIN1** *(links)* | `3` | `/sys/lnb_conf/rfin3` | `0x09` · `ch=1` | `8` (`1 << 3`) |
| **RFIN2** | `2` | `/sys/lnb_conf/rfin2` | `0x09` · `ch=0` | `4` (`1 << 2`) |
| **RFIN3** | `1` | `/sys/lnb_conf/rfin1` | `0x08` · `ch=1` | `2` (`1 << 1`) |
| **RFIN4** *(rechts)* | `0` | `/sys/lnb_conf/rfin0` | `0x08` · `ch=0` | `1` (`1 << 0`) |

---

## 3. LNB-Betriebsmodi (`/sys/lnb_conf/mode`)

| Wert | Modus | Spannung & Ton | DiSEqC / Burst | Einsatzbereich |
| :---: | :--- | :--- | :---: | :--- |
| **`0`** | **Quattro LNB** | Fest pro Port (`rfin0..3`) | Aus | Quattro-LNB (4 feste Ebenen VL/HL/VH/HH) |
| **`1`** | **Quad LNB** | Dynamisch pro Port (13/18 V, 22 kHz) | Aus | Quad-LNB (1–4 Kabel, 1 Satellit) |
| **`2`** | **Single / Mini-DiSEqC** | Dynamisch pro Port (13/18 V, 22 kHz) | **Tone-Burst A/B** | Single-LNB oder 2-Sat-Mini-DiSEqC |
| **`3`** | **LNB off** | **Aus (0 V)**, Tuning blockiert | Aus | Wartung / stromloser Betrieb |

---

## 4. Ebenen-Bitmaske für Quattro (`/sys/lnb_conf/rfin0..3`)

Gilt nur in **`mode=0`**. Aufbau: **`+1`** = Horizontal (18 V) · **`+2`** = High-Band (22 kHz) · **`+16`** = Sat B.

| Wert | Ebene | Sat | Spannung | 22-kHz-Ton |
| :---: | :---: | :---: | :---: | :---: |
| **`0`** | **VL** | Sat A | 13 V | Aus |
| **`1`** | **HL** | Sat A | 18 V | Aus |
| **`2`** | **VH** | Sat A | 13 V | Ein |
| **`3`** | **HH** | Sat A | 18 V | Ein |
| **`16`** | **VL** | Sat B | 13 V | Aus |
| **`17`** | **HL** | Sat B | 18 V | Aus |
| **`18`** | **VH** | Sat B | 13 V | Ein |
| **`19`** | **HH** | Sat B | 18 V | Ein |

---

## 5. Signal- & Ausgangsmatrix (Tuner → Demod → DVB-Adapter)

```text
[F-Buchsen]       [MxL584 Tuner]         [MxL584 Demods]       [XPT TS-Bus]       [TB100 Linux DVB]
 RFIN1..4    ──▶   Tuner 3..0     ──▶     Demod 0..7     ──▶    TS0..TS7    ──▶   /dev/dvb/adapter0..7
                   (Crossbar)             (8x DVB-S2)           (1:1 seriell)      (Hardware-Demux)
```

### Die drei Stufen im Überblick

| Stufe | Von | Nach | Steuerung | Mapping |
| :--- | :--- | :--- | :--- | :--- |
| **1. HF-Crossbar** | `Tuner 0..3` | `Demod 0..7` | `tb100_select_tuner()` | Mode 1/2: 1:1 (`{3, 2, 1, 0}`) · Mode 0: nach `rfin0..3` |
| **2. XPT-Ausgang** | `Demod 0..7` | `TS0..TS7` | `config_mux()` (`0x90700xxx`) | 1:1 seriell (80 MHz, 3-Wire, kein 2:1-Mux) |
| **3. Linux-DVB** | `TS0..TS7` | `adapter0..7` | `tb100_adapter` | 1:1 fest verdrahtet (`TS0` → `adapter0` … `TS7` → `adapter7`) |

### Feste 1:1-Zuordnung der ersten vier Kanäle (Mode 1 & Mode 2)

| Gehäuse-Buchse | MxL584 Tuner | MxL584 Demod | TS-Leitung | Linux DVB-Device |
| :--- | :---: | :---: | :---: | :--- |
| **RFIN1** *(links)* | `Tuner 3` | `Demod 0` | `TS0` | `/dev/dvb/adapter0` |
| **RFIN2** | `Tuner 2` | `Demod 1` | `TS1` | `/dev/dvb/adapter1` |
| **RFIN3** | `Tuner 1` | `Demod 2` | `TS2` | `/dev/dvb/adapter2` |
| **RFIN4** *(rechts)* | `Tuner 0` | `Demod 3` | `TS3` | `/dev/dvb/adapter3` |

*(Hinweis: Im **Quattro-Modus `mode=0`** können zusätzlich `Demod 4..7` → `TS4..TS7` → `/dev/dvb/adapter4..7` dynamisch auf alle vier `Tuner 0..3` geschaltet werden.)*

---

## 6. Test-Beispiele per SSH

### A · Single-LNB an `RFIN4` (Tuner 0)
```sh
echo 2 > /sys/lnb_conf/mode
echo 1 > /sys/lnb_conf/voltage_boost
killall minisatip
minisatip -R /usr/share/minisatip/html -b 3760000:8000000 \
  --delsys 0:dvbs2,1:dvbs2,2:dvbs2,3:dvbs2,4:dvbs2,5:dvbs2,6:dvbs2,7:dvbs2 \
  --adapter-timeout *:0 -e 0 -d *:0-0 &
```

### B · Mini-DiSEqC (Sat A / Sat B) an `RFIN4` (Tuner 0)
```sh
echo 2 > /sys/lnb_conf/mode
echo 1 > /sys/lnb_conf/voltage_boost
killall minisatip
minisatip -R /usr/share/minisatip/html -b 3760000:8000000 \
  --delsys 0:dvbs2,1:dvbs2,2:dvbs2,3:dvbs2,4:dvbs2,5:dvbs2,6:dvbs2,7:dvbs2 \
  --adapter-timeout *:0 -e 0 -d *:0-0 &
```
*(In VLC `src=1` für Sat A bzw. `src=2` für Sat B in der RTSP-URL verwenden.)*

### C · Quad-LNB mit 2 Kabeln an `RFIN4` (Tuner 0) + `RFIN3` (Tuner 1)
```sh
echo 1 > /sys/lnb_conf/mode
echo 1 > /sys/lnb_conf/voltage_boost
killall minisatip
minisatip -R /usr/share/minisatip/html -b 3760000:8000000 \
  --delsys 0:dvbs2,1:dvbs2,2:dvbs2,3:dvbs2,4:dvbs2,5:dvbs2,6:dvbs2,7:dvbs2 \
  --adapter-timeout *:0 -e 0 -e 1 &
```

### D · Quattro-LNB an allen 4 Eingängen (`RFIN1`=HL, `RFIN2`=VL, `RFIN3`=HH, `RFIN4`=VH)
```sh
echo 0 > /sys/lnb_conf/mode
echo 1 > /sys/lnb_conf/rfin3   # RFIN1 = HL (18 V, 0 kHz)
echo 0 > /sys/lnb_conf/rfin2   # RFIN2 = VL (13 V, 0 kHz)
echo 3 > /sys/lnb_conf/rfin1   # RFIN3 = HH (18 V, 22 kHz)
echo 2 > /sys/lnb_conf/rfin0   # RFIN4 = VH (13 V, 22 kHz)
killall minisatip
minisatip -R /usr/share/minisatip/html -b 3760000:8000000 \
  --delsys 0:dvbs2,1:dvbs2,2:dvbs2,3:dvbs2,4:dvbs2,5:dvbs2,6:dvbs2,7:dvbs2 \
  --adapter-timeout *:0 -e 0 -e 1 -e 2 -e 3 &
```

### E · LNB-Stromversorgung abschalten
```sh
echo 3 > /sys/lnb_conf/mode
```

