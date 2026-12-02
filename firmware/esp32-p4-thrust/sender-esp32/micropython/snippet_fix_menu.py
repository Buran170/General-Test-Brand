from machine import UART
import time

u = UART(2, baudrate=115200, tx=17, rx=18, timeout=30, rxbuf=512)


def drain(ms):
    end = time.ticks_ms() + ms
    acc = b""
    while time.ticks_ms() < end:
        if u.any():
            d = u.read(128)
            if d:
                acc += d[:200]
        time.sleep_ms(5)
    return acc[:200]


# 1) 退出设置菜单（如果不在菜单里，s 会进菜单，所以先看当前状态）
u.write(b"s")
time.sleep_ms(300)
r1 = drain(400)
print("AFTER s:", repr(r1[:80]))

# 2) 再发 s：如果在菜单里这是退出；如果刚才 s 把它带进菜单了，这次是退出
if b"Exiting" not in r1:
    u.write(b"s")
    time.sleep_ms(300)
    r2 = drain(400)
    print("AFTER s again:", repr(r2[:80]))

# 3) 发 START
u.write(b"1")
time.sleep_ms(200)
r3 = drain(1200)
print("AFTER 1:", repr(r3[:160]))
