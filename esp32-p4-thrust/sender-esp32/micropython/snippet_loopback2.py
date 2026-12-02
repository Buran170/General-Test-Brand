from machine import UART
import time


def try_uart(num, tx, rx):
    try:
        u = UART(num, baudrate=115200, tx=tx, rx=rx, timeout=100, rxbuf=512)
    except Exception as e:
        print("UART%d init failed: %s" % (num, e))
        return
    msg = b"U%d-TEST" % num
    u.write(msg)
    time.sleep_ms(200)
    got = b""
    end = time.ticks_ms() + 600
    while time.ticks_ms() < end:
        if u.any():
            d = u.read()
            if d:
                got += d
        time.sleep_ms(10)
    print("UART%d tx=%d rx=%d  sent=%r got=%r match=%s"
          % (num, tx, rx, msg, got, got == msg))
    try:
        u.deinit()
    except Exception:
        pass


# GPIO17/18 是 UART1 的 IOMUX 默认脚
try_uart(1, 17, 18)
time.sleep_ms(200)
try_uart(2, 17, 18)
