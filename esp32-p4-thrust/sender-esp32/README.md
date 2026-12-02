# sender-esp32 — 串口 → Wi-Fi 桥

把推力计的串口数据通过 Wi-Fi 转发给 P4 显示终端。**不解析协议，纯字节转发。**

```
[推力计] --UART--> [本板 AP: YUTP] --UDP 广播--> [P4 :3333]   数据
[推力计] <--UART-- [本板 AP: YUTP] <--UDP-------- [P4]         命令
```

本板开一个**开放热点 `YUTP`**，P4 作为客户端连上来。P4 只在连到 `YUTP*` 的网络时才用无线，
否则自动走自己的有线串口。

## 两种实现

| 目录 | 说明 |
|---|---|
| `micropython/main.py` | **已实测可用**（ESP32-S3 N16R8 + MicroPython 1.29） |
| `main.c` | ESP-IDF 版本，**未在真机编译验证** |

推荐先用 MicroPython 版。

## MicroPython 版

### 接线

| 本板 | 接到 |
|---|---|
| GPIO17（TX） | 推力计 **RX** |
| GPIO18（RX） | 推力计 **TX** |
| GND | 共地 |

默认 UART2、115200 8N1，改 `main.py` 顶部的 `UART_TX` / `UART_RX` 即可。

### 部署

```powershell
# 先把 MicroPython 固件刷进去（用户已刷好）
# 然后上传脚本（端口看设备管理器，可能是 COM9/COM10）
python upload.py COM10
```

`upload.py` 是自己写的 raw REPL 上传器。**不能用 `mpremote`**：这块板的 CH340 把
DTR/RTS 接到 EN/BOOT，mpremote 打开串口时的默认电平会把芯片拉进下载模式，
报 `could not enter raw repl`。脚本里显式把 DTR/RTS 拉低就正常了。

也可以用 Thonny 直接保存为 `main.py`。

### 先验链路：TEST_MODE

```python
TEST_MODE = True     # 不接推力计，每 200ms 自己造一行数据
```

而且**响应 START/STOP**：

- 上电是待机状态（和真机一样），不发数据
- P4 按 START → 本板收到 `1` → 开始发
- P4 按 STOP → 收到 `0` → 停

这样不接硬件就能把整条链路验通。确认通了再改成 `False` 接真推力计。

### 跑起来的样子

```
AP up: ssid=YUTP  ip=192.168.4.1  open
uart2 ready: tx=17 rx=18 115200
udp bound :3334 -> 192.168.4.255:3333
*** TEST_MODE: synthetic data, START/STOP respected ***
stat: tx=25 cmd=2 clients=['xx:xx:xx:xx:xx:xx']   ← 每 5 秒一条
```

### 要点

- **广播发数据**（`192.168.4.255:3333`）：不用知道 P4 的 IP，谁在这个热点下谁收
- **监听 3334** 收命令。P4 第一次发命令时还不知道本板地址，会广播到 3334；
  本板一收到命令开始发数据，P4 就学到地址了，之后改单播
- 收到命令原样写进推力计串口（命令自带 `\r`，不用加）
- 断线不用管：UDP 没有连接状态，P4 那边 3 秒没数据会自动回退到有线

## ESP-IDF 版（`main.c`）

逻辑一样，用 UART2 + UDP，需要自己配 `WIFI_SSID` / `WIFI_PASS` / `P4_IP`。
**没在真机编译验证过**，只作为参考。

注意 ESP-IDF 版是 STA 模式（连已有热点），而 MicroPython 版是 AP 模式（自己开热点）。
如果要用 IDF 版，得让 P4 连到同一个热点，SSID 前缀仍然是 `YUTP`。

## 踩过的坑（都是实测踩出来的）

### 1. 排针别数针脚，看丝印

DevKitM-1 上 GPIO17/18 在**印着 `17`/`18` 的那两个孔**，不是"第 19/20 根针"。
接错时现象很有迷惑性：RX 读到的永远是一个 `0x00`。

用这个纯 GPIO 测试可以确认跳线/接线对不对：

```python
from machine import Pin
p17 = Pin(17, Pin.OUT); p18 = Pin(18, Pin.IN)
for v in (1, 0, 1):
    p17.value(v); time.sleep_ms(80); print(v, p18.value())   # 应该跟着变
```

### 2. 仪器会卡在设置菜单里

**这是最难查的一个**。仪的 `1` 在设置菜单里表示"选中第 1 项"，不是 START。
症状：P4 按 START，串口回的是

```
[1] Selected. Input new value and PRESS ENTER:
Value empty. Try again:
```

而不是 `Time= ...`。**发 `s` 退出菜单**就好了。

诱因有两个：之前打开过设置页（P4 发 `4`），或者 S3 复位时 TX 引脚抖动
串进去一个字节。**所以 S3 复位后仪器可能自己停了，再按一次 START 即可。**

### 3. `uart.read()` 不限长度会 MemoryError

50Hz 数据流下，`read()` 按可用字节数一次分配大块内存。这块板是 generic 固件、
**PSRAM 没启用**，堆很小，直接 `MemoryError: allocating 64256 bytes`。

**必须定长读**：`data = uart.read(256)`。

### 4. 源码不能有中文

MicroPython 解析这版固件的非 ASCII 源码会抛 `UnicodeError`，
表现为开机 `SyntaxError`。**脚本保持纯 ASCII（注释也用英文）。**

### 5. `mpremote` 用不了

板载 CH340 把 DTR/RTS 接到 EN/BOOT，mpremote 打开串口时的默认电平
会把芯片拉进下载模式 → `could not enter raw repl`。
用本目录的 `upload.py`（显式拉低 DTR/RTS）。

**上传后必须核对字节数** —— raw REPL 里执行出错也会返回 `OK`，
不校验大小就会出现"上传成功但文件少了一块"→ 开机 `SyntaxError`。
`upload.py` 现在会比对 `os.stat()` 和本地文件大小，并检测 `Traceback`。

## 排障顺序（推荐）

1. **自环**：把 17/18 短接，跑 `snippet_loopback2.py`，两个 UART 都应 `match=True`
2. **纯 GPIO**：`snippet_gpio.py`，`drive=1 read=1` 才对
3. **只接 RX 听开机横幅**：给仪器断电重启，应收到
   `==== Pocket Dyno System V2.1 (Configurable) ====`
   （收到就说明 RX 线、波特率、共地都没问题）
4. **发 `s` 退菜单 + 发 `1`**：应开始出现 `Time= ...` 行
5. 最后才走无线整体联调

## 实测（2026-11-29）

真机跑通的日志：

`
cmd <- 192.168.4.2: b'1\r'                      P4 的 START 经 Wi-Fi 到了
RX: b'Time= 300.306 Thrust= 0.000 Throttle= 0.0 Power= 0.00 Voltage= 16.38 ...'
stat: uart_rx=31818 tx=1082 cmd=9 clients=[..., '192.168.4.2']
`

仪器 50Hz 输出 -> 本板收 31 KB -> 1082 个 UDP 包 -> P4 出曲线。

## 已知限制

- MicroPython 的 `socket` 对 `SO_BROADCAST` 支持因固件而异，脚本里做了 try/except；
  广播发不出去就把 P4 的 IP 填死单播
- 这块 S3 刷的是 generic 固件，**PSRAM 用不了**。数据转发不需要它，
  但堆很小，所以读串口一定要定长
- 长排线容易在 S3 复位瞬间往仪器 RX 串入噪字节。频繁出现的话，
  在 S3 的 TX 与 3.3V 之间加一个 10k 上拉，或把线缩短