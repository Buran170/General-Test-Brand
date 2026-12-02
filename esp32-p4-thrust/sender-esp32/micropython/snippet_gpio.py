from machine import Pin
import time

# 纯 GPIO 测试：忽略 UART，直接驱动 17 并读 18
p17 = Pin(17, Pin.OUT)
p18 = Pin(18, Pin.IN)

for v in (1, 0, 1, 0):
    p17.value(v)
    time.sleep_ms(80)
    print("drive=%d read=%d" % (v, p18.value()))

# 也读一下这两个脚自身上拉时的状态
p17.init(Pin.IN)
time.sleep_ms(50)
print("idle(no pull): p17=%d p18=%d" % (p17.value(), p18.value()))

p17.init(Pin.IN, Pin.PULL_UP)
p18.init(Pin.IN, Pin.PULL_UP)
time.sleep_ms(50)
print("pull-up: p17=%d p18=%d" % (p17.value(), p18.value()))
