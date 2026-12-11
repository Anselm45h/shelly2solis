"""Passiver Mitschnitt am RS485-Bus zwischen Solis und Shelly2Solis.

USB-RS485-Adapter parallel an A/B haengen (nur zuhoeren, nichts senden) und starten:
    python tools/bus_monitor.py COM4            (Log nach bus_log.csv)
    python tools/bus_monitor.py COM4 mylog.csv

Erkennt jede Solis-Anfrage (FC03/FC04, 8 Byte) und die Antwort des ESP32 und meldet:
  * Anfragen ohne Antwort (Timeout 300 ms; eine Antwort mit 65 Registern dauert allein ~140 ms auf dem Bus,
    die Spalte antwort_ms enthaelt diese Uebertragungszeit)  -> Failsafe-Schweigen oder verlorene Antwort
  * Antworten mit falscher CRC oder falscher Laenge -> Stoerung / Timing auf dem Bus
  * Fehlerantworten (Exception)
  * Pausen im Polling (> 1,5 s)
  * unbekannte Bytes
Jede Minute eine Zusammenfassung. Benoetigt pyserial (pip install pyserial).
Die Zeiten sind durch USB-Latenz unter Windows auf ca. +-16 ms ungenau.
"""
import csv
import sys
import time

import serial

PORT = sys.argv[1] if len(sys.argv) > 1 else "COM4"
LOG = sys.argv[2] if len(sys.argv) > 2 else "bus_log.csv"
ADDR = 1
REPLY_TIMEOUT = 0.3


def crc16(data: bytes) -> int:
    crc = 0xFFFF
    for b in data:
        crc ^= b
        for _ in range(8):
            crc = (crc >> 1) ^ 0xA001 if crc & 1 else crc >> 1
    return crc


def crc_ok(frame: bytes) -> bool:
    return len(frame) >= 4 and crc16(frame[:-2]) == (frame[-2] | frame[-1] << 8)


def is_request(b: bytes) -> bool:
    return len(b) == 8 and b[0] == ADDR and b[1] in (3, 4) and crc_ok(b)


def main():
    ser = serial.Serial(PORT, 9600, bytesize=8, parity="N", stopbits=1, timeout=0.01)
    f = open(LOG, "a", newline="")
    w = csv.writer(f, delimiter=";")
    w.writerow(["zeit", "ereignis", "antwort_ms", "reg13_w", "details"])
    print(f"Hoere auf {PORT}, Log: {LOG}  (Strg+C beendet)")

    buf = bytearray()
    pending = None  # (t_request, request_bytes)
    last_req = None
    stats = dict(req=0, ok=0, noreply=0, badcrc=0, exc=0, junk=0, maxdelay=0.0)
    t_sum = time.time()

    def log(ev, delay="", reg13="", details=""):
        ts = time.strftime("%H:%M:%S") + f".{int(time.time() * 1000) % 1000:03d}"
        w.writerow([ts, ev, delay, reg13, details])
        f.flush()
        if ev != "ok":
            print(ts, ev, delay, details)

    while True:
        chunk = ser.read(512)
        now = time.time()
        if chunk:
            buf += chunk

        # Timeout der offenen Anfrage
        if pending and now - pending[0] > REPLY_TIMEOUT:
            stats["noreply"] += 1
            log("KEINE ANTWORT", details=pending[1].hex(" "))
            pending = None

        progress = True
        while progress and buf:
            progress = False
            if pending and len(buf) >= 8 and is_request(bytes(buf[:8])):
                # neue Anfrage, obwohl die alte unbeantwortet ist
                stats["noreply"] += 1
                log("KEINE ANTWORT", details="naechste Anfrage kam vorher")
                pending = None
            if pending:
                # Antwort erwartet: normal, Exception oder Muell
                if len(buf) >= 3 and buf[0] == ADDR and buf[1] & 0x80:
                    if len(buf) < 5:
                        break
                    fr = bytes(buf[:5]); del buf[:5]
                    stats["exc"] += 1
                    log("EXCEPTION", details=fr.hex(" "))
                    pending = None; progress = True; continue
                want = 2 * (pending[1][4] << 8 | pending[1][5])
                if len(buf) >= 3 and buf[0] == ADDR and buf[1] == pending[1][1] and buf[2] == want:
                    n = 5 + buf[2]
                    if len(buf) < n:
                        if now - pending[0] > REPLY_TIMEOUT:
                            fr = bytes(buf); buf.clear()
                            stats["badcrc"] += 1
                            log("ANTWORT ZU KURZ", details=f"{len(fr)} von {n} Byte")
                            pending = None
                        break
                    fr = bytes(buf[:n]); del buf[:n]
                    delay = (now - pending[0]) * 1000
                    if crc_ok(fr):
                        stats["ok"] += 1
                        stats["maxdelay"] = max(stats["maxdelay"], delay)
                        reg13 = ""
                        start = pending[1][2] << 8 | pending[1][3]
                        if start <= 13 and (13 - start) * 2 + 4 < n:
                            o = 3 + (13 - start) * 2
                            v = fr[o] << 8 | fr[o + 1]
                            reg13 = v - 65536 if v > 32767 else v
                        log("ok", f"{delay:.0f}", reg13)
                    else:
                        stats["badcrc"] += 1
                        log("CRC FALSCH", f"{delay:.0f}", details=fr[:12].hex(" ") + " ...")
                    pending = None; progress = True; continue
            # Anfrage suchen
            if len(buf) >= 8 and is_request(bytes(buf[:8])):
                req = bytes(buf[:8]); del buf[:8]
                t = now
                if last_req and t - last_req > 1.5:
                    log("PAUSE IM POLLING", details=f"{(t - last_req) * 1000:.0f} ms")
                last_req = t
                stats["req"] += 1
                pending = (t, req)
                progress = True
                continue
            if len(buf) >= 3 and (not pending or not (buf[0] == ADDR and buf[1] in (3, 4, 0x83, 0x84))):
                buf.pop(0)
                stats["junk"] += 1
                progress = True

        if now - t_sum >= 60:
            print(time.strftime("%H:%M:%S"),
                  "Minute: Anfragen {req}, ok {ok}, ohne Antwort {noreply}, CRC/Laenge {badcrc}, "
                  "Exception {exc}, Muellbytes {junk}, max. Antwortzeit {maxdelay:.0f} ms".format(**stats))
            stats = dict(req=0, ok=0, noreply=0, badcrc=0, exc=0, junk=0, maxdelay=0.0)
            t_sum = now


if __name__ == "__main__":
    try:
        main()
    except KeyboardInterrupt:
        pass
