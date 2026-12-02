from machine import UART
import time

BAUDS = (9600, 19200, 38400, 57600, 115200, 230400)

for b in BAUDS:
    try:
        u = UART(2, baudrate=b, tx=17, rx=18, timeout=50, rxbuf=2048)
    except Exception as e:
        print(b, "init fail", e)
        continue

    # 先发个 START，也许每档都要
    try:
        u.write(b"1")
    except Exception:
        pass

    n = 0
    head = bytearray()
    end = time.ticks_ms() + 700
    while time.ticks_ms() < end:
        if u.any():
            d = u.read()
            if d:
                n += len(d)
                if len(head) < 80:
                    head += d[:80 - len(head)]
        time.sleep_ms(5)

    printable = sum(1 for c in head if 32 <= c < 127)
    pct = (printable * 100 // len(head)) if head else 0
    print("%6d: %4d bytes, printable %3d%%  %r" % (b, n, pct, bytes(head[:60])))
    try:
        u.deinit()
    except Exception:
        pass
    time.sleep_ms(100)
