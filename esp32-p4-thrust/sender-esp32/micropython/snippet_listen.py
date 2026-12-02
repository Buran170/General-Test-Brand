from machine import UART
import time

u = UART(2, baudrate=115200, tx=17, rx=18, timeout=50, rxbuf=1024)


def listen(ms):
    n = 0
    head = bytearray()
    end = time.ticks_ms() + ms
    while time.ticks_ms() < end:
        if u.any():
            d = u.read()
            if d:
                n += len(d)
                if len(head) < 120:
                    head += d[:120 - len(head)]
        time.sleep_ms(5)
    return n, bytes(head)


# 1) 静默监听，什么都不发
u.read()
n1, h1 = listen(3000)
print("PASSIVE 3s:", n1, "bytes", h1[:80])

# 2) 发 START 再听
u.write(b"1")
n2, h2 = listen(3000)
print("AFTER 1:", n2, "bytes", h2[:80])

# 3) 再发一次，看是不是每次只回一个字节
u.write(b"1")
n3, h3 = listen(1500)
print("AFTER 1 again:", n3, "bytes", h3[:80])
