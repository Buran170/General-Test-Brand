"""
在 MicroPython 板上执行一段代码并打印输出（走 raw REPL）。

用途：不打乱 main.py，临时跑个测试片段。执行完会自动软复位，让 main.py 重新跑。

用法: python run_snippet.py COM10 snippet.py
"""

import serial
import sys
import time

PORT = sys.argv[1] if len(sys.argv) > 1 else "COM9"
SNIP = sys.argv[2]
BAUD = 115200


def wait_for(ser, token, timeout=8.0):
    end = time.time() + timeout
    buf = b""
    while time.time() < end:
        chunk = ser.read(ser.in_waiting or 1)
        if chunk:
            buf += chunk
            if token in buf:
                return buf
        else:
            time.sleep(0.01)
    return buf


def main():
    ser = serial.Serial(PORT, BAUD, timeout=0.2)
    ser.dtr = False
    ser.rts = False
    time.sleep(0.3)

    # 打断正在跑的 main.py，退出可能的 raw 模式
    ser.reset_input_buffer()
    for _ in range(3):
        ser.write(b"\x02")
        time.sleep(0.1)
        ser.write(b"\x03")
        time.sleep(0.15)
    time.sleep(0.2)
    ser.reset_input_buffer()

    ser.write(b"\x01")                      # 进 raw REPL
    r = wait_for(ser, b"raw REPL", 5)
    if b"raw REPL" not in r:
        print("进不了 raw REPL:", r[-120:])
        return 1

    code = open(SNIP, "rb").read()
    ser.write(code + b"\x04")
    resp = wait_for(ser, b"\x04>", 20)

    # 输出夹在 OK 和 \x04 之间
    parts = resp.split(b"\x04")
    body = parts[0]
    if body.startswith(b"OK"):
        body = body[2:]
    print("--- 板子输出 ---")
    print(body.decode("utf-8", "replace"))

    if b"Traceback" in resp:
        print("--- 有异常，完整响应 ---")
        print(resp.decode("utf-8", "replace"))

    # 软复位，让 main.py 重新跑起来
    ser.write(b"\x02")
    time.sleep(0.3)
    ser.write(b"\x04")
    time.sleep(0.5)
    ser.close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
