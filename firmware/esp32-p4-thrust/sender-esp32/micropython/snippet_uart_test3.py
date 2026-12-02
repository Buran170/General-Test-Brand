from machine import UART
import time

u = UART(2, baudrate=115200, tx=17, rx=18, timeout=50, rxbuf=1024)

# 先停一下再开始，确保从干净状态计数
u.write(b"0")
time.sleep_ms(200)
u.read()

u.write(b"1")

n = 0
head = bytearray()
t0 = time.ticks_ms()
end = t0 + 2000

while time.ticks_ms() < end:
    if u.any():
        d = u.read()
        if d:
            n += len(d)
            if len(head) < 240:
                head += d[:240 - len(head)]
    time.sleep_ms(5)

dt = time.ticks_diff(time.ticks_ms(), t0)
print("BYTES:", n, "in", dt, "ms  ->", (n * 1000 // dt if dt else 0), "B/s")
print("HEAD:", repr(bytes(head[:200])))
