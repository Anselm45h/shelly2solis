"""Fragt den ESP32 so ab, wie es der Solis tut (FC03, Register 0..64, alle 0,5 s),
und zeigt die dekodierten Werte. Zum Testen am Schreibtisch mit dem USB-RS485-Adapter
(A-A, B-B, Wechselrichter dabei NICHT am Bus).

    pip install pyserial
    python poll_like_solis.py COM4
"""
import struct
import sys
import time

import serial


def crc16(data: bytes) -> int:
    crc = 0xFFFF
    for b in data:
        crc ^= b
        for _ in range(8):
            crc = (crc >> 1) ^ 0xA001 if crc & 1 else crc >> 1
    return crc


def main():
    port = sys.argv[1] if len(sys.argv) > 1 else "COM4"
    req = bytes([1, 3, 0, 0, 0, 65])
    req += struct.pack("<H", crc16(req))
    with serial.Serial(port, 9600, bytesize=8, parity="N", stopbits=1, timeout=0.3) as s:
        while True:
            s.reset_input_buffer()
            t0 = time.perf_counter()
            s.write(req)
            resp = s.read(5 + 130)
            dt = (time.perf_counter() - t0) * 1000
            if len(resp) < 5:
                print(f"keine Antwort ({len(resp)} Bytes) -> Failsafe aktiv oder Verkabelung pruefen")
            elif struct.unpack("<H", resp[-2:])[0] != crc16(resp[:-2]):
                print("CRC-Fehler", resp.hex())
            else:
                r = struct.unpack(">65H", resp[3:-2])
                s16 = lambda v: v - 65536 if v >= 32768 else v
                s32 = lambda hi, lo: struct.unpack(">i", struct.pack(">HH", hi, lo))[0]
                print(f"{dt:5.0f} ms  U={r[11]/10:.1f} V  I={r[12]/100:.2f} A  P={s16(r[13])} W  "
                      f"Q={s16(r[14])} var  S={s16(r[15])} VA  PF={s16(r[16])/100:.2f}  f={r[17]/100:.2f} Hz  "
                      f"Bezug={s32(r[60], r[61])/100:.2f} kWh  Einsp={s32(r[62], r[63])/100:.2f} kWh")
            time.sleep(max(0, 0.5 - (time.perf_counter() - t0)))


if __name__ == "__main__":
    main()
