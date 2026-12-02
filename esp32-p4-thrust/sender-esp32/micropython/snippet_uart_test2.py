from machine import UART
import time

u = UART(2, baudrate=115200, tx=17, rx=18, timeout=50, rxbuf=2048)

# 连发三次 START，排除命令没到的可能
for _ in range(3):
    u.write(b"1")
    time.sleep_ms(120)

acc = b""
end = time.ticks_ms() + 5000
while time.ticks_ms() < end:
    if u.any():
        d = u.read()
        if d:
            acc += d
    time.sleep_ms(10)

print("TOTAL BYTES:", len(acc))
print("HEX:", acc[:120].hex())
print("REPR:", repr(acc[:120]))
