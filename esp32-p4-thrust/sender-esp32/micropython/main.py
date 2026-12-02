"""
UART -> Wi-Fi bridge (MicroPython, ESP32-S3-DevKitM-1)

    [dyno meter] --UART--> [this board AP: YUTP] --UDP broadcast--> [P4 display]
    [dyno meter] <--UART-- [this board AP: YUTP] <--UDP------------ [P4 commands]

Notes:
  * This board opens an OPEN AP named YUTP. The P4 joins it as a client.
    The P4 only uses Wi-Fi when the joined SSID starts with "YUTP",
    otherwise it falls back to its own wired UART.
  * Data is sent by UDP broadcast to 192.168.4.255:3333, so this board
    does not need to know the P4's IP address.
  * The P4 learns this board's address from the incoming packets and sends
    commands (START/STOP/Tare/Set) back to this board's port 3334.
  * ASCII only -- MicroPython on this build chokes on non-ASCII source.

Wiring (ESP32-S3-DevKitM-1 J1 header):
    J1-19 GPIO17 (TX) -> meter RX  (PA10)
    J1-20 GPIO18 (RX) <- meter TX  (PA9)
    J1-22 GND         -- meter GND
"""

import network
import socket
import time
from machine import UART, Pin

# ==================== CONFIG ====================

SSID = "YUTP"          # open AP name (P4 checks this prefix)
CHANNEL = 1

UART_ID = 2            # UART2 (UART0 is the USB console)
UART_TX = 17           # J1-19 -> meter RX
UART_RX = 18           # J1-20 <- meter TX
UART_BAUD = 115200

P4_UDP_PORT = 3333     # P4 listens here for data
LOCAL_PORT = 3334      # this board listens here for commands
BROADCAST = "192.168.4.255"   # AP subnet broadcast

TEST_MODE = False      # True = generate fake data, no meter needed

LED = 2                # onboard LED, blinks on command (None to disable)

# ================================================


def start_ap():
    ap = network.WLAN(network.AP_IF)
    ap.active(False)
    time.sleep_ms(200)
    # authmode=0 is OPEN; password must be empty
    ap.config(ssid=SSID, password="", authmode=0,
              channel=CHANNEL, max_clients=4)
    ap.active(True)

    for _ in range(50):
        if ap.active():
            break
        time.sleep_ms(100)

    ip = ap.ifconfig()[0]
    print("AP up: ssid=%s ip=%s open" % (SSID, ip))
    return ap


def main():
    led = Pin(LED, Pin.OUT) if LED is not None else None

    ap = start_ap()

    uart = UART(UART_ID, baudrate=UART_BAUD, tx=UART_TX, rx=UART_RX,
                bits=8, parity=None, stop=1, timeout=5, rxbuf=1024)
    print("uart%d ready: tx=%d rx=%d %d" % (UART_ID, UART_TX, UART_RX, UART_BAUD))

    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    try:
        sock.setsockopt(socket.SOL_SOCKET, socket.SO_BROADCAST, 1)
    except Exception as e:
        print("WARN: SO_BROADCAST unavailable:", e)

    sock.bind(("0.0.0.0", LOCAL_PORT))
    sock.setblocking(False)
    print("udp bound :%d -> %s:%d" % (LOCAL_PORT, BROADCAST, P4_UDP_PORT))

    if TEST_MODE:
        print("*** TEST_MODE: synthetic data, START/STOP respected ***")

    t = 0.0
    n_tx = 0
    n_cmd = 0
    n_rx = 0                 # bytes received from meter UART (key diagnostic)
    shown = 0
    rxacc = b""
    last_stat = time.ticks_ms()
    running = False          # idle at boot; starts sending after '1'

    while True:
        # ---- UART -> Wi-Fi ----
        try:
            if TEST_MODE:
                if running:
                    t += 0.05
                    ph = t % 12.0
                    thr = (ph / 8.0 * 100.0) if ph < 8.0 else ((12.0 - ph) / 4.0 * 100.0)
                    thrust = 0.00025 * thr * thr
                    line = ("Time=%.2f Thrust=%.2f Throttle=%.1f Power=%.1f "
                            "Voltage=11.80 Current=%.2f\r"
                            % (t, thrust, thr, thrust * 8 + 5, thrust * 0.7))
                    sock.sendto(line.encode(), (BROADCAST, P4_UDP_PORT))
                    n_tx += 1
                    time.sleep_ms(200)
                else:
                    time.sleep_ms(30)
            else:
                if uart.any():
                    # 定长读：不限长度的 read() 会按可用字节数一次分配大块内存，
                    # 50Hz 数据流下一不小心就 MemoryError（这块板没有 PSRAM）
                    data = uart.read(256)
                    if data:
                        n_rx += len(data)
                        sock.sendto(data, (BROADCAST, P4_UDP_PORT))
                        n_tx += 1

                        # print the first few lines so we can eyeball the content
                        if shown < 3:
                            rxacc += data
                            while True:
                                i1 = rxacc.find(b"\r")
                                i2 = rxacc.find(b"\n")
                                idxs = [x for x in (i1, i2) if x >= 0]
                                if not idxs:
                                    if len(rxacc) > 200:
                                        rxacc = rxacc[-100:]
                                    break
                                i = min(idxs)
                                line0 = rxacc[:i]
                                rxacc = rxacc[i + 1:]
                                if line0:
                                    shown += 1
                                    print("RX:", line0[:90])
                                    if shown >= 3:
                                        break
        except OSError as e:
            print("send err:", e)
            time.sleep_ms(200)

        # ---- Wi-Fi -> UART (commands from P4) ----
        try:
            while True:
                d, addr = sock.recvfrom(256)
                if not d:
                    break
                uart.write(d)
                n_cmd += 1

                if TEST_MODE:
                    c = d[:1]
                    if c == b"1":
                        running = True
                        print("START")
                    elif c == b"0":
                        running = False
                        print("STOP")

                if led:
                    led.value(1)
                    time.sleep_ms(20)
                    led.value(0)
                print("cmd <- %s: %r" % (addr[0], d))
        except OSError:
            pass            # no data, normal

        # ---- status every 5s ----
        now = time.ticks_ms()
        if time.ticks_diff(now, last_stat) > 5000:
            last_stat = now
            try:
                clients = ap.status("stations")
            except Exception:
                clients = "?"
            print("stat: uart_rx=%d tx=%d cmd=%d clients=%s"
                  % (n_rx, n_tx, n_cmd, clients))


main()
