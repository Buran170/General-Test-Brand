# General-Test-Brand

推力测试台（thrust test bench）相关工程备份。两套固件配合工作：

```
┌──────────────┐   UART 115200    ┌──────────────┐   Wi-Fi (UDP)   ┌──────────────┐
│ Pocket Dyno  │ ───────────────► │  ESP32-S3    │ ──────────────► │  ESP32-P4    │
│ STM32F407    │ ◄─────────────── │  串口桥      │ ◄────────────── │  显示屏      │
│ 采集板       │   命令回传        │  AP: YUTP    │   命令单播       │  800x480     │
└──────────────┘                  └──────────────┘                 └──────────────┘
```

| 目录 | 内容 |
|---|---|
| [`esp32-p4-thrust/`](esp32-p4-thrust/) | ESP32-P4 显示终端：曲线、开机自检、设置页、数据保存与分析 |
| [`stm32-pocket-dyno/`](stm32-pocket-dyno/) | STM32F407 采集板固件（Pocket Dyno System V2.1） |

---

## 一、ESP32-P4 显示终端（`esp32-p4-thrust/`）

### 硬件

- 板子：**ESP32-P4-WIFI6-Touch-LCD-4.3**（Waveshare）
- SoC：ESP32-P4，2 核 RISC-V，32 MB Flash / 30.8 MB PSRAM
- 屏：MIPI-DSI 480×800 面板，适配层旋转成 **800×480 横屏**
- 触摸：GT911（I2C 地址 0x14 或 0x5D，看复位时 INT 电平）
- Wi-Fi：板载 ESP32-C6 协处理器（`esp_hosted` + `esp_wifi_remote`，SDIO 连接）
- 存储：TF 卡（SDIO 4 线）+ USB 大容量存储（插 OTG 口后 PC 直接读卡）

### 软件栈

- ESP-IDF **v6.1.1**
- LVGL **9.5.0** + `esp_lv_adapter`
- Waveshare BSP `waveshare/esp32_p4_wifi6_touch_lcd_4_3 ==1.0.1`

### 编译

```bash
idf.py set-target esp32p4
idf.py build
idf.py -p <PORT> flash
```

> `managed_components/` 没有提交（约 261 MB）。第一次编译时 ESP-IDF 会按
> `dependencies.lock` 自动从组件仓库拉取。

### 功能

- **开机自检**：12 项真实硬件检查（芯片/Flash/PSRAM/内存/屏/触摸/串口/电池/SD 卡/音频/USB/网络），
  全过响一声"对焦确认"音
- **推力曲线**：50 Hz 数据全量上屏（~45 fps），双 Y 轴、可选通道、自适应量程
- **设置页**：Wi-Fi 连接（自绘键盘）、亮度/音量、自动保存开关
- **Pins 页**：40PIN 排座定义，竖屏显示
- **数据保存**：START~STOP 之间录原始文本 → Save 写 SD 卡（`dyno_NNN.txt`）
- **数据分析**：选文件 → 全程曲线（可拖动/缩放）→ 最大推力/功率/电流、时长、平均推力、总冲量；
  支持重命名和删除
- **无线链路**：SSID 前缀 `YUTP` 作为开关，连上走 UDP，否则回退有线串口

细节见 [`esp32-p4-thrust/README.md`](esp32-p4-thrust/README.md)。

### 串口桥（`esp32-p4-thrust/sender-esp32/`）

ESP32-S3 读采集板 UART，开开放热点 `YUTP`，把收到的字节 UDP 广播给 P4；
反向接收 P4 的命令并写回串口。

- MicroPython 版：`micropython/main.py`（**已实测**，含 TEST_MODE 假数据）
- ESP-IDF 版：`main.c`（未在真机验证）

接线（ESP32-S3-DevKitM-1）：`GPIO17`→采集板 RX，`GPIO18`←采集板 TX，GND 共地。

---

## 二、STM32F407 采集板（`stm32-pocket-dyno/`）

### 硬件

- MCU：**STM32F407ZGTX**
- 传感器：**AD7190**（24 位 Σ-Δ ADC，SPI1，推力）
- 功率计量：**INA228**（I2C1，0x40，电压/电流/功率）
- 油门输入：TIM1 输入捕获（PE9，测 PWM 脉宽）
- 接口：USART1（PA9/PA10，115200 8N1）+ USB CDC（PA11/PA12，0483:5740）

### 软件

- STM32CubeIDE **1.19.0** 工程，HAL 库 STM32CubeF4 V1.28.3
- `Core/` 业务代码，`USB_DEVICE/` CDC 实现，`Drivers/` HAL，`Middlewares/` USB Device 库

### 编译

用 STM32CubeIDE 打开 `Pocket Dyno System.ioc` 同目录的 `.project`，
或者直接 Import 这个目录作为 Existing Project。Flash 起始地址 `0x08000000`。

### 串口协议

**遥测（每秒约 50 行，`\r\n` 结尾）**

```
Time= 0.001 Thrust= 0.000 Throttle= 0.0 Power= 0.24 Voltage= 16.39 Current= 0.01
```

**命令（单字节，不需要回车）**

| 字符 | 作用 |
|---|---|
| `1` | 开始采集 |
| `0` | 停止 |
| `2` | 复位 |
| `3` | 去皮（Tare） |
| `4` 或 `s` | 进入/退出设置菜单 |

⚠️ **注意**：仪器处于设置菜单时，`1` 表示"选中菜单第 1 项"，不会开始采集。
遇到按 START 没反应，先发 `s` 退出菜单。

**USB 与 USART1 是等价的两条通路**：`Dyno_Print()` 同时写两边，
`Dyno_GetChar()` 从两边合收，字节顺序各自保持。所以插 USB 或接串口都能用。

细节见 [`stm32-pocket-dyno/固件还原说明.md`](stm32-pocket-dyno/固件还原说明.md)。

---

## 备份说明

本仓库是**源码备份**，不含编译产物：

- `build/`、`Debug/`、`Release/`：可再生
- `managed_components/`：由 `dependencies.lock` 驱动 ESP-IDF 自动拉取
- `sdkconfig` 已提交，保证配置可复现

最后更新：2026-12-02
