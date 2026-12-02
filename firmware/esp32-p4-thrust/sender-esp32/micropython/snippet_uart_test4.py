from machine import UART
import time

u = UART(2, baudrate=115200, tx=17, rx=18, timeout=20, rxbuf=512)

u.write(b"1")

n = 0
head = b""
line = b""
firstline = None
end = time.ticks_ms() + 1500

while time.ticks_ms() < end:
    if u.any():
        d = u.read(128)          # 定长读，避免一次分配大缓冲
        if d:
            n += len(d)
            if len(head) < 160:
                head = head + d[:160 - len(head)]
            if firstline is None:
                line += d
                i1 = line.find(b"\r")
                i2 = line.find(b"\n")
                idxs = [x for x in (i1, i2) if x >= 0]
                if idxs:
                    firstline = line[:min(idxs)]
    time.sleep_ms(2)

print("BYTES:", n)
print("HEAD:", repr(head[:100]))
print("FIRSTLINE:", repr(firstline))
