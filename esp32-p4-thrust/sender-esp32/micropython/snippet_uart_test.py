from machine import UART
import time

u = UART(2, baudrate=115200, tx=17, rx=18, timeout=200, rxbuf=1024)

print("send START")
u.write(b"1")

n = 0
first = None
lines = []
acc = b""
end = time.ticks_ms() + 2500

while time.ticks_ms() < end:
    if u.any():
        d = u.read()
        if d:
            n += len(d)
            if first is None:
                first = d
            acc += d
            while True:
                i1 = acc.find(b"\r")
                i2 = acc.find(b"\n")
                idxs = [x for x in (i1, i2) if x >= 0]
                if not idxs:
                    break
                i = min(idxs)
                ln = acc[:i]
                acc = acc[i + 1:]
                if ln and len(lines) < 4:
                    lines.append(ln)
    time.sleep_ms(20)

print("RX BYTES:", n)
for ln in lines:
    print("LINE:", ln[:90])
