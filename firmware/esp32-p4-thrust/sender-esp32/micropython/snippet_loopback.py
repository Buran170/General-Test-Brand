from machine import UART
import time

# 自环测试：把 GPIO17(TX) 和 GPIO18(RX) 短接后运行
u = UART(2, baudrate=115200, tx=17, rx=18, timeout=100, rxbuf=1024)

msg = b"LOOPBACK-TEST-12345"
u.write(msg)

time.sleep_ms(200)

got = b""
end = time.ticks_ms() + 800
while time.ticks_ms() < end:
    if u.any():
        d = u.read()
        if d:
            got += d
    time.sleep_ms(10)

print("SENT:", msg)
print("GOT:", got)
print("MATCH:", got == msg)
