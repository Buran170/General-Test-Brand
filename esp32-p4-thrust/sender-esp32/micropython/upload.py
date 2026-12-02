"""
Upload main.py to a MicroPython board via raw REPL.

Why not mpremote: the CH340 on this board wires DTR/RTS to EN/BOOT, and
mpremote's default line levels on open push the chip into download mode
("could not enter raw repl"). We drive DTR/RTS low explicitly instead.

Usage:  python upload.py COM10
"""

import serial
import sys
import time

PORT = sys.argv[1] if len(sys.argv) > 1 else "COM9"
BAUD = 115200
SRC = r"D:\ESP32\p4-thrust\sender-esp32\micropython\main.py"
DST = "main.py"


def wait_for(ser, token, timeout=6.0):
    end = time.time() + timeout
    buf = b""
    while time.time() < end:
        chunk = ser.read(ser.in_waiting or 1)
        if chunk:
            buf += chunk
            if token in buf:
                return buf
        else:
            time.sleep(0.01)
    return buf


def hard_sync(ser):
    """Make sure we are at a REPL prompt, not in raw mode or mid-script."""
    ser.reset_input_buffer()
    for _ in range(3):
        ser.write(b"\x02")      # exit raw REPL if we were in it
        time.sleep(0.1)
        ser.write(b"\x03")      # Ctrl-C interrupts a running script
        time.sleep(0.15)
    time.sleep(0.2)
    ser.reset_input_buffer()


def enter_raw(ser):
    hard_sync(ser)
    ser.write(b"\x01")          # Ctrl-A -> raw REPL
    r = wait_for(ser, b"raw REPL", 5)
    if b"raw REPL" not in r:
        return False, r[-120:]
    return True, r


def exec_block(ser, code, timeout=6.0):
    ser.write(code.encode() + b"\x04")
    resp = wait_for(ser, b"\x04>", timeout)
    if b"\x04>" not in resp:
        return None                 # no response at all
    if b"Traceback" in resp:
        return None                 # 执行出错（例如 MemoryError），要重试这一块
    head = resp.split(b"\x04")[0]
    if b"OK" not in head:
        return None
    return head


def do_upload(ser):
    ok, info = enter_raw(ser)
    if not ok:
        print("  enter raw REPL failed:", info)
        return False

    # 通道自检
    r = exec_block(ser, "print(7)")
    if r is None or b"7" not in r:
        print("  handshake failed:", r)
        return False

    if exec_block(ser, "f=open('%s','wb')" % DST) is None:
        print("  open() failed")
        return False

    src = open(SRC, "rb").read()
    total = 0
    step = 256
    for i in range(0, len(src), step):
        chunk = src[i:i + step]
        r = None
        for _ in range(3):
            r = exec_block(ser, "f.write(%r)" % chunk)
            if r is not None:
                break
            time.sleep(0.25)
        if r is None:
            print("  write failed at %d bytes" % total)
            return False
        total += len(chunk)

    if exec_block(ser, "f.close()") is None:
        print("  close() failed")
        return False

    # 关键：核对板上的字节数，少了就是丢了块
    r = exec_block(ser, "import os; print(os.stat('%s')[6])" % DST)
    if r is None:
        print("  stat failed")
        return False

    digits = b"".join(bytes([c]) for c in r if 48 <= c <= 57)
    got = int(digits) if digits else -1
    print("  board has %d bytes, local has %d" % (got, len(src)))
    return got == len(src)


def main():
    ser = serial.Serial(PORT, BAUD, timeout=0.2)
    ser.dtr = False
    ser.rts = False
    time.sleep(0.3)

    for attempt in (1, 2):
        print("upload attempt %d" % attempt)
        try:
            if do_upload(ser):
                ser.write(b"\x02")          # leave raw REPL
                time.sleep(0.3)
                ser.write(b"\x04")          # Ctrl-D -> soft reset, runs main.py
                time.sleep(0.5)
                ser.close()
                print("upload OK (%d bytes)" % len(open(SRC, "rb").read()))
                return 0
        except Exception as e:
            print("  error:", e)
        time.sleep(0.5)

    ser.close()
    return 1


if __name__ == "__main__":
    sys.exit(main())
