# 推力监测与分析系统 + MCP Pilot

**驻波动力工程实验室** —— 推力测试台的完整软硬件：**PC 上位机 + ESP32-P4 手持控制器 + STM32F407 推力采集板**。

| 组成 | 跑在哪 | 技术栈 | 规模 |
| --- | --- | --- | --- |
| **PC 上位机** | 浏览器 | 单文件 HTML + Web Serial API | 1,892 行 / 220 KB |
| **P4 手持控制器** | ESP32-P4-WIFI6-Touch-LCD-4.3 | ESP-IDF 6.1 + LVGL 9.5 | 自有 C 约 10,000 行 |
| **STM32 推力采集板** | STM32F407ZGTX | STM32Cube HAL + USB CDC | 同上 |
| **串口桥** | ESP32-S3 | MicroPython | 约 200 行 |

```
                      ┌──────────────────────────────┐
   PC / 平板          │  上位机 index.html           │
   Chrome / Edge ────►│  Web Serial 直连             │
                      └──────────────┬───────────────┘
                                     │ USB CDC / UART 115200
                      ┌──────────────▼───────────────┐
                      │  STM32F407 推力采集板        │
                      │  AD7190 称重 + INA228 功率   │
                      └──────┬────────────────┬──────┘
                             │ UART           │ USB
                      ┌──────▼──────┐         │
                      │ ESP32-S3    │         │
                      │ 串口桥      │──Wi-Fi──┐
                      │ AP: YUTP    │ UDP     │
                      └─────────────┘         │
                      ┌───────────────────────▼──────┐
                      │  ESP32-P4 手持控制器         │
                      │  800×480 触摸 · LVGL 9       │
                      └──────────────────────────────┘
```

三种用法互不冲突：**PC 上位机**做深度分析与 MCP 电调调试；**P4 手持控制器**脱离 PC 现场看曲线、
存数据、做离线分析；两者读的是同一套遥测格式。P4 还可以经 **ESP32-S3 串口桥**无线连接采集板。

## 仓库结构

```
General-Test-Brand/
├── README.md               # 本文件：整机文档（上位机 + 固件全部在这里）
├── index.html              # 上位机（单文件，Tailwind 已内联）
├── src/tailwind.css        # Tailwind 源（构建用）
├── scripts/build-css.mjs   # 构建脚本
├── package.json            # 仅构建用，运行页面不需要
│
└── firmware/
    ├── esp32-p4-thrust/    # ESP32-P4 手持控制器（ESP-IDF 工程）
    │   ├── main/           # 应用代码
    │   ├── sender-esp32/   # ESP32-S3 串口桥（MicroPython + IDF 两版）
    │   └── test/           # 60 秒样例数据
    └── stm32-pocket-dyno/  # STM32F407 推力采集板（CubeIDE 工程）
        ├── Core/           # 业务代码
        ├── USB_DEVICE/     # CDC 实现
        ├── Drivers/        # ST HAL + CMSIS（厂商代码）
        └── Middlewares/    # ST USB Device 库（厂商代码）
```

### 代码构成

按字节算，C 占绝大多数（8.3 MB，97%），HTML 只有 220 KB —— **但其中 7.9 MB 是 ST 的 HAL/CMSIS
厂商代码**（约 14.7 万行，不算自己写的）。只看自有代码：

| 语言 | 占比 | 说明 |
| --- | --- | --- |
| C | **~60 %** | 62 个文件 / 10,092 行 |
| HTML | ~36 % | 单文件 1,892 行 —— 体积大是因为 **Tailwind CSS 整个内联进去了**，逻辑只有几百行 JS |
| Python | ~3 % | ESP32-S3 串口桥 |

> "看着 HTML 多"是两个原因叠加：① `index.html` 是单个 220 KB 的大文件，在文件列表里很显眼；
> ② 自有 C 代码分散在 62 个小文件里，平均每个才 6 KB。按逻辑量算，C 才是主体。

## 目录

- [仓库结构](#仓库结构)
  - [代码构成](#代码构成)
- [快速开始](#快速开始)
  - [PC 上位机](#pc-上位机)
  - [P4 手持控制器](#p4-手持控制器)
  - [STM32 推力采集板](#stm32-推力采集板)
- [一、PC 上位机](#一pc-上位机)
  - [功能总览](#功能总览)
  - [硬件与固件要求](#硬件与固件要求)
  - [推力台串口协议](#推力台串口协议)
  - [MCP 调试模块](#mcp-调试模块)
  - [架构说明](#架构说明)
  - [样式构建](#样式构建)
  - [常见问题](#常见问题)
  - [安全须知](#安全须知)
  - [上位机文件结构](#上位机文件结构)
- [二、ESP32-P4 手持控制器](#二esp32-p4-手持控制器)
  - [技术特点](#技术特点)
  - [使用说明](#使用说明)
  - [硬件](#硬件)
  - [依赖](#依赖)
  - [接线（推力计）](#接线推力计)
  - [界面](#界面)
  - [Wi-Fi 是怎么接上的](#wi-fi-是怎么接上的)
  - [与 S3 版的差异](#与-s3-版的差异)
  - [P4 上踩的三个坑](#p4-上踩的三个坑)
  - [数据分析页](#数据分析页)
  - [数据保存（Save → SD 卡）](#数据保存save--sd-卡)
  - [性能](#性能)
  - [外设实测（2026-11-29）](#外设实测2026-11-29)
  - [Wi-Fi 串口链路（推力计无线接入）](#wi-fi-串口链路推力计无线接入)
  - [实测验证过的协议（真机）](#实测验证过的协议真机)
  - [已跑通的部分](#已跑通的部分)
  - [构建 / 烧录](#构建--烧录)
  - [待办](#待办)
  - [坑的完整记录](#坑的完整记录)
  - [曲线帧率实测（2026-11-29）](#曲线帧率实测2026-11-29)
- [三、STM32F407 推力采集板](#三stm32f407-推力采集板)
  - [技术特点](#技术特点-1)
  - [硬件接口](#硬件接口)
  - [串口协议](#串口协议)
  - [使用说明](#使用说明-1)
  - [编译与烧录](#编译与烧录)
  - [与上位机的命令差异](#与上位机的命令差异)
  - [已知限制](#已知限制)
- [致谢与许可](#致谢与许可)

---

## 快速开始

### PC 上位机

1. 下载 `index.html`，用 **Chrome 或 Edge(89+)** 直接打开（双击即可，`file://` 协议下 Web Serial 可用）。
2. **Tailwind CSS 已预编译并内联进 `index.html`，加载页面不再需要联网**；Chart.js / SheetJS / Font Awesome 仍走 CDN。
   因此在无外网环境使用曲线绘制与导入导出会受影响，**MCP 调试模块完全离线可用**。
3. 推力采集：在「实时采集」页选择波特率（默认 115200）→ 连接串口 → 开始记录。
4. 电调调试：切到「MCP 调试」页，选择波特率（MCSDK 默认 1843200）→ 连接串口，握手完成后即可调速与观测。

> Firefox / Safari 不支持 Web Serial API，无法使用串口相关功能。

### P4 手持控制器

```bash
cd firmware/esp32-p4-thrust
idf.py set-target esp32p4
idf.py build
idf.py -p <PORT> flash          # 首次编译会按 dependencies.lock 自动拉取 261 MB 组件
```

### STM32 推力采集板

用 **STM32CubeIDE 1.19.0** 导入 `firmware/stm32-pocket-dyno/`（`Pocket Dyno System.ioc` 同目录的 `.project`），
Build → Flash，起始地址 `0x08000000`。

---

## 一、PC 上位机

**单文件网页上位机** —— 零安装、单 HTML 文件，集**推力台实时采集**、**测试数据离线分析**、
**油门曲线主动控制**与 **MCSDK 电调调试(MCP Pilot)** 四大功能于一体。基于 Web Serial API 直连硬件，
Chrome / Edge 打开即用，无需驱动、无需后端、无需安装任何软件。


### 功能总览

#### ① 实时采集

通过 USB CDC 串口接收推力台数据帧,实时绘制推力 / 功率 / 节流阀开度多轴曲线(Chart.js),并显示推力、功率、电压、电流、油门五项即时读数。支持记录启停、曲线清空,以及油门快捷控制条(可调用「油门控制」页保存的预设曲线)。数据可一键导出为 **TXT / CSV / XLSX** 三种格式。

#### ② 文件分析

导入历史测试数据(TXT / CSV / XLSX,列名自适应解析,兼容负值电流等边界情况),提供:

- 数据平滑(可调窗口)与**双滑块分析窗口选择器**,剔除测试前后无效段
- 推力、功率、效率(g/W)、响应特性等多维统计与联动曲线
- 自动生成分析报告(峰值 / 均值 / 波动率等指标分栏呈现)

#### ③ 油门控制

T/t 油门曲线可视化编辑器:

- **Catmull-Rom 样条插值**并做单调性钳制,曲线平滑且不越界
- 逐段斜率检查,过陡段落给出警告
- 预设保存 / 加载 / 导出,可在「实时采集」页一键调用
- 执行时以 **20 Hz** 频率下发油门指令,执行进度在实时曲线上以游标同步标注
- **急停**:线性斜坡回零而非瞬间切断,保护动力系统;离开实时采集页自动触发急停

#### ④ MCP 调试(MCP Pilot)

面向 **ST MCSDK 6.x**(FOC / 六步)生成固件的电调调试台,相当于把 Motor Pilot 的核心功能搬进浏览器。详见 [MCP 调试模块](#mcp-调试模块)。

### 硬件与固件要求

| 模块 | 要求 |
| --- | --- |
| 推力台 | STM32F407ZGT6 + AD7190(24-bit 称重 ADC)+ INA228(功率计),USB CDC 虚拟串口,按下述 ASCII 协议输出 |
| 电调(MCP) | 任意 MCSDK **6.x** 生成的固件(FOC 或六步),USART 已启用 MCP;高速波形需勾选 MCP Datalog(默认开启) |
| 浏览器 | Chrome / Edge 89+,`file://` 本地打开或 HTTPS 部署 |
| 串口芯片 | 高波特率(1843200)建议使用 CP2102N / CH343 / FT232H 或原生 USB CDC |

### 推力台串口协议

**下行(设备 → 上位机)**:ASCII 行协议,字段名匹配大小写不敏感、顺序无关:

```text
Time=1.234 Thrust=12.56 Throttle=45.0 Power=230.4 Voltage=22.1 Current=10.42
```

`Time` 与 `Thrust` 为必需字段(无 `Time` 时以记录起点自动计时),其余字段可选,负值(如反向电流)均可正确解析。

**上行(上位机 → 设备)**:油门指令,20 Hz 周期发送:

```text
T=45.0\n
```

### MCP 调试模块

#### 协议实现

协议栈从 MCSDK 6.x 生成源码(`aspep.c` / `mcp.c` / `register_interface.c` / `mcpa.c`)逐字节比对实现,非猜测拼凑:

| 层 | 内容 |
| --- | --- |
| ASPEP 传输层 | 32-bit 小端帧头 + **CRC-4**(x⁴+x+1,双查找表);Beacon 能力协商(不匹配自动采纳板卡参数重发)→ Ping → CONNECTED;NACK 错误码解码;失步按字节滑动重对齐 |
| MCP 应用层 | `GET/SET_DATA_ELEMENT`、`START/STOP_MOTOR`、`STOP_RAMP`、`FAULT_ACK`;单命令窗口 + 队列串行化;调速走 `MC_REG_SPEED_RAMP`(int32 RPM + uint16 ms,负值反转) |
| MCPA 数据流 | 高速异步采样流(`u32 时间戳 + s16 样本序列 + Mark 尾字节`),Mark 校验丢弃换配置瞬间的残留包 |

#### 功能

- **实时监控**:转速(实测/目标)、母线电压、功率级温度、状态机名称、FOC 电流量(Iq/Id/Vq/Vd);固件不支持的寄存器自动从轮询中剔除并提示
- **故障面板**:u32 故障字按位解码,红色 = 当前故障、黄色 = 历史未确认,`FAULT_OVER` 时 ACK 按钮自动点亮
- **调速控制**:滑块 + 数值 + 斜坡时长 + 量程设置,预设快捷键,写入 / 写入并启动 / 终止斜坡 / **大号急停**
- **转速曲线**:实测与目标双线趋势图,30/60/180 s 窗口,CSV 记录导出
- **高速波形示波器**:三相电流(Ic = −Ia−Ib 实时合成)、三相电压(Vα/Vβ 按 ST 符号约定逆 Clarke 变换)、Iq/Id、六步 BEMF 五种预设;抽取率 ÷1~÷32;**采样率由数据包时间戳对墙钟自动校准**并显示实测 kSa/s;自动读取 `MC_REG_SCALE_CONFIG` 预填 A/V 物理单位换算系数(可手改,留空显示原始 s16);波形 CSV 导出
- **寄存器读写**:常用寄存器下拉直读直写(含速度环 / 电流环 KP·KI 在线整定),显示有符号 / 无符号 / 十六进制三种视图
- **通信控制台**:带时间戳的原始帧十六进制收发日志,CRC 错误与异步包计数

#### 使用提示

- 波特率默认 **1843200**(MCSDK 生成工程 USART 默认值),若固件修改过请对应选择
- 支持 M1/M2 双电机切换
- 带宽参考:4 通道 ÷2 @16 kHz ≈ 64 kB/s,1843200 波特(≈184 kB/s)充裕;低波特率下请增大抽取率,否则丢包
- 若发现 B/C 两相互换,属 Clarke 符号约定差异(工具与 ST 固件一致),不影响幅值 / 频率判读
- 连接前请关闭 Motor Pilot 等占用同一串口的程序

### 架构说明

**单文件、双模块、物理隔离。**

MCP Pilot 以 base64 形式内嵌于 `index.html`,首次切换到「MCP 调试」页时解码并装入带 `allow="serial"` 权限委托的 **iframe** 中运行。两个模块的 CSS、JS、DOM 完全隔离,互不污染,可各自独立迭代;推力采集与电调调试**各用各的串口,可同时工作**,切换标签页不断连(iframe 隐藏但不销毁)。

MCP 页顶部提供两个兜底出口:

- **弹出独立窗口** —— 个别浏览器环境下 iframe 无法弹出串口选择框时使用,功能完全相同
- **下载独立版** —— 从合并文件中还原逐字节一致的独立 `mcp_pilot.html`

### 样式构建

页面样式用 **Tailwind CSS**,并且是**预编译后内联**进 `index.html` 的 —— 分发时依然只有一个文件、双击即用,且**不依赖 `cdn.tailwindcss.com`**。

> 早期版本引用的是 Tailwind Play CDN。它在浏览器里**运行时**扫描 DOM、现算 CSS 再注入 `<style>`,官方定位为原型工具:除了要多下载一个编译器、产生首屏闪烁(FOUC)、每次刷新都重算一遍之外,还**强制要求联网**。对一个常在无外网台架环境使用的串口上位机来说不可接受,因此改为预编译内联。

改完 `index.html` 中的类名后需要重新构建:

```bash
npm install        # 首次
npm run build:css  # 扫描源码 → 生成 CSS → 压缩 → 内联进 index.html
```

| 文件 | 作用 |
| --- | --- |
| `src/tailwind.css` | Tailwind 入口(`@tailwind base/components/utilities`) |
| `tailwind.config.js` | `darkMode: 'class'` 等配置(同时供编辑器 IntelliSense 使用) |
| `scripts/build-css.mjs` | 构建脚本:剔除旧产物 → 编译 → 压缩 → 写回 |
| `build/tailwind.css` | 产物副本,仅供排查,**不参与页面加载** |

> ⚠️ **Tailwind 版本锁定 v3,请勿升级到 v4。** 本项目大量使用 `!w-16`、`!py-1`、`!text-[10px]` 这类**前缀式** `!important` 修饰符,v4 已改为后缀式(`w-16!`);升级会让这些样式**静默失效**。

产物位于 `index.html` 中 `<!-- tailwind:start -->` / `<!-- tailwind:end -->` 标记之间,**请勿手工编辑该区块**。脚本每次都会先剔除旧产物再扫描,故可反复执行而不会滚雪球。

### 常见问题

**Q:点「连接串口」没有任何反应?**
确认使用 Chrome/Edge;确认地址栏是 `file://` 或 `https://`(http 非本机地址不行);MCP 页内若无反应,改用「弹出独立窗口」。

**Q:MCP 握手超时?**
依次检查:波特率是否与固件 USART 一致(默认 1843200)、TX/RX 是否交叉、固件是否在运行、Motor Pilot 是否占用了串口。控制台会显示 Beacon 重试过程。

**Q:高速波形提示"固件不支持异步数据流"?**
工程生成时未启用 MCP Datalog,在 MC Workbench / CubeMX 的 MCP 配置中勾选后重新生成固件。

**Q:波形通道全是零?**
该寄存器在当前固件中无流式指针(如六步固件没有 Ia/Ib),换用对应预设(六步选 BEMF)。

**Q:实时采集页图表空白?**
Chart.js 走 CDN,首次打开需联网加载;Tailwind 已内联,不依赖网络。MCP 模块不受影响。

### 安全须知

本工具直接控制旋转动力设备。测试前固定好被测对象与桨叶防护;油门曲线执行中**切换页面会触发急停**属预期行为;MCP 急停按钮发送 `STOP_MOTOR`,但**任何软件急停都不能替代物理断电开关**。请在具备紧急断电条件的环境下进行测试。

### 上位机文件结构

```text
index.html          # 主程序(含内嵌 MCP Pilot 与内联 Tailwind CSS),唯一需要分发的文件
mcp_pilot.html      # MCP Pilot 独立版(可选,也可从 index.html 内一键导出)
README.md
package.json        # 仅用于构建 Tailwind CSS,运行页面不需要
tailwind.config.js
src/tailwind.css
scripts/build-css.mjs
.vscode/            # 本地运行/调试配置(静态服务器 + Chrome/Edge 调试)
```


---

## 二、ESP32-P4 手持控制器

### 技术特点

| 特点 | 说明 |
| --- | --- |
| **50 Hz 数据全量上屏** | 不是抽稀显示。环形缓冲 + 20 ms 取数，曲线稳定在 **45 fps**（之前 10 fps 是因为 UI 每 100 ms 只取 1 个点） |
| **12 项开机自检** | 芯片/Flash/PSRAM/内存/屏/触摸/串口/电池/SD 卡/音频/USB/网络，**全部调真实 API**，任何一项失败标红且不响通过音 |
| **双 Y 轴曲线** | 左轴推力（自适应量程）、右轴油门/功率/电压电流（固定量程），最多同时两条，可随时切换 |
| **数据落盘** | START~STOP 之间的**原始文本**存 PSRAM（2 MB ≈ 8 分钟），Save 写成 FAT32 文本，PC 直接能读 |
| **插 USB 变 U 盘** | TinyUSB MSC 托管 SD 卡，插 OTG 口 PC 出现盘符，**和固件写卡自动切换归属**，不打架 |
| **离线分析** | 选文件 → 全程曲线（拖动 + 7 档缩放）→ 最大推力/功率/电流、时长、平均推力、**总冲量 ∫F dt** |
| **无线/有线自动切换** | 连到 `YUTP*` 网络就走 UDP，否则回退本地串口；判定不看配置文件，看**当前 SSID** |
| **广播式发现** | P4 不知道发送端地址时广播命令到 3334，从收到的包学到地址后转单播 |
| **触摸坐标自校准** | BSP 只转画面不转触摸，自己装 `custom_touch_read` 做 `x=py, y=479-px` 变换 |
| **无中文字体也不崩** | LVGL 只有 Montserrat（无 CJK），所有屏上文案强制 ASCII——踩过一次 `"%d 项异常"` 显示成方块的坑 |

---

### 使用说明

#### 开机

上电 → **自检页**（约 4 秒，逐项打勾）→ 自动进推力界面。

- 全过：绿字 `ALL PASS` + 一声"对焦确认"提示音
- 有异常：红字 `N FAILED: 项名`，该项色块标红，**不响提示音**

#### 推力界面（横屏 800×480）

```
┌─────────────────────────────────────────────┬──────────────┐
│ THRUST CURVE                        [LIVE]  │ Thrust  0.00 │
│ ┌─────────────────────────────────────────┐ │ Power   0.0  │
│ │          推力曲线（左轴 N）              │ │ Throttle 0 % │
│ │          油门曲线（右轴 %）              │ │ Voltage 0.00V│
│ └─────────────────────────────────────────┘ │ Current 0.00A│
│ [Thrust(N)] [Throttle] [Power(W)] [Voltage] │              │
├─────────────────────────────────────────────┴──────────────┤
│ [START] [Save] [Reset] [Tare] [Set] [Clear] [Setting]      │
└────────────────────────────────────────────────────────────┘
```

**底部按钮**

| 按钮 | 作用 |
| --- | --- |
| **START / STOP** | 开始/停止采集（蓝色=未运行，绿色=运行中显示 STOP）。同时控制录制 |
| **Save** | 把上一次 START~STOP 录到的数据写进 TF 卡（`/sdcard/dyno_NNN.txt`） |
| **Reset** | 让采集板把计时归零 |
| **Tare** | 去皮（清零推力零点） |
| **Set** | 打开采集板参数设置（灵敏度/PWM 上下限等） |
| **Clear** | 清空当前曲线（不影响已存文件） |
| **Setting** | 进设置页 |

**中排色块**是曲线通道选择：点一下切换该通道是否上屏（最多两条，选第三条会顶掉最早的）。

#### 保存与取数据（三种方式）

1. **卡拔下来插读卡器** —— 最省事，标准 FAT32 文本
2. **插 USB OTG 线** —— 板子变 U 盘，PC 出现盘符，直接拷 `dyno_*.txt`
   （注意：PC 占着卡时按 Save 会提示 `PC is using the card`，拔线即可恢复）
3. **局域网/其他工具** —— 文件就是纯文本，怎么拿都行

> 设置页里可开 **Auto-save on STOP**：STOP 时自动存，开关状态重启后保持。
> 没录到数据时不会静默——会提示 `auto-save: no data captured`。

#### 数据分析（Setting → Analysis）

1. 列表里选一个 `.txt`（**任意** .txt，PC 拷进来的也行）
2. 看全程曲线：
   - **拖动**：底部滑杆，或在曲线上左右划
   - **缩放**：`+` / `−` 切 100/200/400/800/1600/3200/全部，`Full` 一键看全程
   - **统计**：最大推力、最大功率、最大电流（带出现时刻）、时长+采样数、平均推力、总冲量
3. 每行右侧 **Rename / Delete** 可改名、删除

#### 设置页（横屏）

- **Wi-Fi**：Scan → 点网络 → 自绘键盘输密码 → Connect
- **System**：屏幕亮度、音量、Auto-save 开关、电池电压
- 右上角：**Analysis**（数据分析）、**Pins**（40PIN 排座定义，竖屏）

#### 常见问题

| 现象 | 原因 / 处理 |
| --- | --- |
| 按 START 曲线不动 | 采集板可能停在**设置菜单**里，`1` 被当成"选中菜单第 1 项"。发 `s` 退出菜单 |
| 自检 SD CARD 失败 | 没插卡，或卡被 PC 当 U 盘占着（会显示 `in use by PC`） |
| 触摸点不准 | GT911 地址可能在 0x14/0x5D 之间变化，自检页会显示实际地址 |
| 曲线卡顿 | 看屏幕角落的 FPS/CPU：CPU 低=没喂数据，CPU 高=真画不动 |

---

### 硬件

| 项 | 值 |
|---|---|
| 芯片 | ESP32-P4（双核 RISC-V + LP 核） |
| 屏 | 4.3" IPS 480×800，MIPI-DSI 2-lane，ST7701 |
| 触摸 | GT911，I2C 地址 0x5d，SCL=GPIO8 / SDA=GPIO7 |
| 存储 | 32MB Nor Flash + 封装内 32MB PSRAM |
| 串口 | COM8（USB-TO-UART，CH343） |

**界面用横屏 800×480**（面板原生竖屏，靠 `ESP_LV_ADAPTER_ROTATE_90` 转过来）。

### 依赖

```yaml
lvgl/lvgl: "9.5.0"
waveshare/esp32_p4_wifi6_touch_lcd_4_3: "==1.0.1"   # 官方 BSP：屏+触摸+LVGL适配层
```

显示和触摸一行都不用自己写：

```c
bsp_display_start_with_config(&cfg);   // MIPI-DSI + GT911 + LVGL 端口
bsp_display_backlight_on();
bsp_display_lock(-1);                  // 所有 LVGL 调用必须在这对里面
...建界面...
bsp_display_unlock();
```

`tear_avoid_mode = ESP_LV_ADAPTER_TEAR_AVOID_MODE_TRIPLE_PARTIAL` 是 BSP 自带的三缓冲局部刷新，防撕裂。

### 接线（推力计）

| 排座 | GPIO | 接到 |
|---|---|---|
| **15** | GPIO21 | 推力计 **TX**（P4 收） |
| **17** | GPIO22 | 推力计 **RX**（P4 发） |
| 19 | GND | 共地 |

115200 8N1。协议和 S3 版完全一致（`Time=… Thrust=…` 文本行）。

### 界面

开机先过一遍**自检页**，跑完再进推力界面。

#### 开机自检

**十二项**，全部走真实 API，不是写死的勾：

| 项 | 用什么检查 | 实测值 |
|---|---|---|
| CHIP | `esp_chip_info()` | ESP32-P4 2 核 rev v3.2 |
| FLASH | `esp_flash_get_size()` | 32 MB |
| PSRAM | `heap_caps_get_total_size(SPIRAM)` | 30.8 MB |
| HEAP | `heap_caps_get_free_size(INTERNAL)` | 167 KB |
| DISPLAY | `lv_display_get_*_resolution()` | 800×480 |
| TOUCH | `i2c_master_probe(0x5D/0x14)` —— **真的去问 GT911 答不答** | @0x14 acked |
| METER UART | `thrust_meter_ready()` + 已收字节数 | UART1 ready |
| BATTERY | `hw_bat_voltage()` | 4.14 V (95%) |
| **SD CARD** | `esp_vfs_fat_info("/sdcard")` | 31/31 GB free |
| **AUDIO** | `hw_audio_probe()` —— **真的把 ES8311 打开一次** | ES8311 ready |
| **USB MSC** | `sd_storage_usb_ok()` | MSC ready |
| WI-FI (C6) | `wifi_mgr_ready()`（hosted 握手完成） | linked |

- 用定时器逐项跑（90ms 一项），进度条跟着走，结果用 `OK`/`FAIL`/`WAIT` 色块标
- **12 项排成双列**（每列 6 项）——单列 40px 行高放不下 480 高的屏
- 全过显示绿色 `ALL PASS`，有异常显示红色 `N 项异常`
- **Wi-Fi 最多等 3 秒**。C6 的 hosted 握手本身就要 3 秒左右，等不到只标 `WAIT`（不算失败），
  因为那是启动慢不是故障
- 自检约 3 秒（大部分是等 C6），之后自动切到推力界面

两个踩过的点：

- `statvfs()` 在 FAT VFS 上拿不到块信息（`f_blocks` 为 0），容量要改用 **`esp_vfs_fat_info()`**
- AUDIO 这一项会真的打开 codec（约 200ms），打开后常驻，后面的提示音直接复用这个句柄
- **屏上显示的字符串必须是 ASCII**。LVGL 的 Montserrat 字体没有中文字形，
  失败汇总曾经写成 `"%d 项异常"`，屏上就成了一片空白/方块。
  现在失败时显示 `2 FAILED: SD CARD AUDIO`（最多列 3 项，多出来的用 `+` 省略）

代码在 `ui_selftest.c`。注意：**结束时必须 `lv_timer_del(s_timer)`**，
否则定时器会每 90ms 又调一次完成回调，把主界面反复重建（踩过这个坑，
表现出来就是日志里 `thrust ui ready` 刷屏）。

```
THRUST CURVE                                        LIVE
 20.0 N                                            100.0 %
┌───────────────────────────────────────────────────────┐
│  曲线区 580x294                                        │
└───────────────────────────────────────────────────────┘
 0                                                  0
[Thrust (N)][Throttle (%)][Power (W)][Voltage (V)][Current (A)]
                            右列：Thrust / Power / Throttle / Voltage / Current
[START] [Reset] [Tare] [Set] [Clear] [Pins]
```

#### 按钮

- **START / STOP**：直接给推力计发 `1` / `0`，按钮本身就是状态指示
- **Reset** `2`、**Tare** `3`（带确认框，显示当前读数）、**Set** `4`（5 个变量的编辑页，带返回）
- **Clear**：清空曲线和数字
- **Pins**：打开 40PIN 定义页

#### 曲线选择（最多同时两条）

底部那排彩色按钮就是曲线开关，**点一下勾选、再点一下取消**：

- 左轴跟「先选的那条」，右轴跟「后选的那条」
- 选满两条后再点第三条 → **最早那条自动取消**（先进先出），日志会打印 `drop oldest 'xxx'`
- 每条曲线有自己的纵轴量程，左上/右上角显示当前上限和单位（`20.0 N` / `100.0 %`）
- 量程自动缩放：超过上限 95% 就抬到 1.2 倍（油门固定 0~100% 不缩放）
- **换曲线会清掉那个槽位的历史**（LVGL 的两个系列是复用的，不做数据搬移），
  换上去的曲线从当前值重新画

曲线通道定义在 `ui_thrust.c` 的 `s_ch[]` 表里，加一条只要往里加一行，
颜色、单位、缩放系数一次配好。

#### 设置页（横屏）

点底部 **Setting** 打开，**横屏 800×480**，右侧滑入 + 淡入（ease_out）。

两个标签页：

- **Wi-Fi**：扫描 → 点列表项 → 输密码 → 连接，状态行显示 `Connected <SSID> <IP>`
- **System**：屏幕亮度、音量两个滑杆 + 电池电压/电量；另有进入 **Pins** 的入口

亮度走 `bsp_display_brightness_set()`（LEDC PWM），音量走 `esp_codec_dev_set_out_vol()`。
**两个值都不持久化**，重启回到 100% / 70%。

音量第一次调会打开 codec（约 200ms），所以切到 System 标签时会用一个后台任务提前预热，
避免第一次拖滑杆卡一下；之后 codec 常驻，调音量就是纯寄存器写入。
（顺带一提：提示音 `hw_beep_focus()` 现在也不再关闭 codec。）

#### Pins 页（竖屏）

从**设置页右上角的绿色 Pins 按钮**进入，是一个**独立的竖屏 480×800 页面** ——
把设备转 90° 竖着拿看。

- 40 个脚按丝印排（奇数左列、偶数右列），颜色分 5V / 3V3 / GND / GPIO / I2C / USB
- 四个功能预设：`All` / `Thrust`(15,17,19) / `I2C`(2,4,5,6) / `UART0`(7,9,10)，选中后无关的脚压暗

实现上是建一个 480×800 的容器、整体旋转 270° 抵消适配层给画布做的 90°，
在面板原生坐标系里就是正的；触摸命中 LVGL 会走逆变换，能点准。

**键盘不能用 `lv_keyboard`**。它内部靠 `lv_buttonmatrix` 算按键命中，在旋转容器里会错位：
实测点 `Q` 出 `l`、点 `A` 出回车、点数字出 `k`，全都跑到行尾去了。
而**普通 `lv_button` 的命中是准的**（同一个弹框里的 Cancel/Connect 一直正常）。

所以密码键盘是自绘的：45 个普通按钮拼 QWERTY（数字行 + 三行字母 + shift + DEL + 符号 + 空格），
代码在 `ui_settings.c` 的 `build_keypad()`。shift 切换大小写是改按钮标签实现的。

#### 过场动画

| 页面 | 动画 | 为什么这么做 |
|---|---|---|
| 自检 → 推力页 | **分组错时入场**：曲线区从左滑入（40ms 起）、数字列从右滑入（90ms 起）、控件区从下升起（140ms 起），260ms `ease_out`，总共约 0.4s | 页面不旋转，动画很便宜（同类未旋转动画实测 57fps） |
| 设置页 进 | 从右侧滑入 + 淡入，280/240ms，`ease_out` | 同上，不旋转 |
| 设置页 出 | 向右滑出 + 淡出，220/210ms，`ease_in` | 淡出用**单个动画**负责 opa 并在完成回调里删页面，两个动画抢同一属性会打架 |
| Pins 页 | **背光渐隐** | 它是旋转容器，见下 |

为什么 Pins 页（旋转容器）不能用 LVGL 动画：每帧都要把整块 480×800 重新渲染到临时层
再做旋转采样，实测帧率掉到个位数。所以用**背光渐隐**（硬件 PWM，动画期间 GUI 零重绘）：

```
进 → 背光 100→0（130ms, ease_in）→ 黑屏期间建页面 → 强制渲染 → 背光 0→100（200ms, ease_out）
出 → 背光 100→0 → 隐藏页面逼底下重绘 → 强制渲染 → 删对象 → 等 60ms → 背光 0→100
```

两个坑：**亮之前必须 `lv_refr_now()`**（否则第一帧是半成品）；
**删页面不能直接删**（DSI 三缓冲会把旧帧留在屏上），要先 HIDDEN → 渲染 → 删 → 隔 60ms 再开背光。

### Wi-Fi 是怎么接上的

P4 自身没有 Wi-Fi/蓝牙射频，板载 **ESP32-C6-MINI** 模组，通过 **SDIO** 和 P4 通信。
接法是标准的 esp-hosted 主从架构：

```yaml
# main/idf_component.yml
espressif/esp_wifi_remote: ">=1.6,<2.0"    # 把 esp_wifi_* 调用转成 RPC
espressif/esp_hosted:      ">=2.12,<3.0"   # SDIO 传输 + 从机管理
```

上层代码**和普通 ESP32 完全一样**：`esp_wifi_init / scan_start / connect`，
不用写任何 hosted 专用初始化（`wifi_mgr.c` 是从 S3 那块板原样搬过来的）。

实测启动日志：

```
I H_SDIO_DRV: Reset slave using GPIO[54]
I sdio_wrapper: SDIO master: Slot 1, Data-Lines: 4-bit Freq(KHz)[40000 KHz]
I sdio_wrapper: GPIOs: CLK[18] CMD[19] D0[14] D1[15] D2[16] D3[17] Slave_Reset[54]
I transport: Identified slave [esp32c6]
W transport: Version mismatch: Host [2.13.0] > Co-proc [0.0.0] ==> Upgrade co-proc
I wifi_mgr: wifi sta started (remote via C6)
I RPC_WRAP: ESP Event: wifi station started
```

**版本不匹配的警告可以忽略**（C6 上的 hosted 固件比主机端老），功能正常。
要消掉这个警告就得刷 C6 的固件，目前没必要。

注意 SDIO 用的是 P4 的专用脚（CLK18/CMD19/D14-D17/复位54），**不占用 40PIN 排座的 GPIO**。

### 与 S3 版的差异

| | S3 `lcd35b` | P4 `p4-thrust` |
|---|---|---|
| LVGL | 8.4 | **9.5** |
| 屏 | 320×480 QSPI（AXS15231B） | 480×800 MIPI-DSI（ST7701） |
| 朝向 | 竖屏 | **横屏 800×480** |
| 刷新 | 全屏 22ms，5~10fps | BSP 三缓冲局部刷新 |
| WiFi | 有（设置页） | 有（设置页，经板载 C6 协处理器） |
| 引脚表页 | 有（32 脚） | 有（40 脚，见定义页） |

### P4 上踩的三个坑

1. **排座 7/9 号（GPIO37/38）是 UART0 控制台脚**，不能拿来接推力计。
   一开始接在那里，结果把自己的日志读回来 → 解析失败 → 打警告 → 又被读回来，
   日志越滚越长。改到 GPIO21/22，同时在解析层加了一道"认出本机日志就丢掉"的保险。
2. **不能读 stdin**。P4 的控制台是 UART0（CH343），stdin 会把本机 TX 的内容听回来，
   同样形成自激循环。S3 那块用 USB-Serial/JTAG 做控制台没这问题，所以 S3 版有 stdin 那路。
3. **BSP 只旋转画面，不旋转触摸坐标**。这个最坑：
   - `display_manager` 把分辨率换成 800×480，用 PPA 旋转输出
   - 但 `esp_lv_adapter_input_touch.c` 的读回调**直接交原始坐标**，没有任何变换
   - 触摸芯片仍报 480×800 的原生坐标 → 点哪都不对

   官方给的接口是 `esp_lv_adapter_set_touch_callbacks()` 里的 `custom_touch_read`：
   它把 `esp_lcd_touch_handle_t` 和原始点交给你，坐标缩放由适配层后续处理。
   实测标定出来的变换是：

   ```c
   x = py;                  // py 是原生 Y（0..799）
   y = 479 - px;            // px 是原生 X（0..479）
   ```

   注意是 `479 - px` 不是 `799 - py` —— 我先按顺时针推的公式差 180°，
   上板点了才知道。**这组数值是试出来的，不是推出来的**。

### 数据分析页

入口在 **Setting → 右上角 Analysis**。两个视图：

**1. 文件列表** —— 列出卡上所有 `.txt`（**不限 `dyno_` 前缀**，PC 拷进来的也能看），
显示文件名和大小，新的排在前面。每行右侧有 **Rename** / **Delete**，点行体本身是打开。

> 曾经只认 `dyno_*.txt`，结果把文件重命名成 `test1.txt` 后它就从列表里"消失"了
> ——文件还在卡上，只是被过滤掉了。现在按 `.txt` 后缀走。

**2. 曲线视图** ——

- **全程曲线**：推力（蓝，左轴）＋ 油门（黄，右轴）
- **拖动**：底部滑杆，或在曲线上左右划
- **缩放**：`+` / `−` 切换窗口（100 / 200 / 400 / 800 / 1600 / 3200 / 全部），`Full` 一键看全程
- **6 格统计**：最大推力、最大功率、最大电流（都带出现时刻）、时长＋采样数、平均推力、**总冲量**（∫F dt，N·s）

#### 两个实现上的取舍

**① 抽稀**。LVGL 的 chart 是按点画线的，20000 个点会卡到几百毫秒。
所以窗口内超过 **1000 点就按步长抽稀**——看全程时精度换流畅，放大到局部时自然就密了。

**② 纵轴固定成整份文件的最大值**，不随窗口自适应。
否则拖动时纵轴会一直跳，看不出"这个峰值比刚才那段高多少"这种对比。

#### 内存

采样点存 PSRAM：一条 8 分钟的记录约 24000 点 × 24 字节 ≈ 576 KB，
上限设的是 48000 点。

### 数据保存（Save → SD 卡）

底部 **Save** 按钮把**上一次 START~STOP 之间收到的原始文本**写进 TF 卡：

```
/sdcard/dyno_001.txt    ← 序号自动递增，不覆盖旧文件
```

文件内容就是串口原文，一行一个采样：

```
Time= 0.001 Thrust= 1.234 Throttle= 50.0 Power= 12.30 Voltage= 11.80 Current= 0.05
Time= 0.021 Thrust= 1.240 Throttle= 50.5 Power= 12.40 Voltage= 11.79 Current= 0.06
```

**存原始字节、不存解析后的结构体**：PC 上记事本/Excel 直接能看，
以后解析器改了也不影响历史数据。

实现要点：

- 录制跟着 START/STOP 走：START 清空并开始，STOP 收尾
- **自动保存开关**在 `Setting → System → Auto-save on STOP`：
  打开后 STOP 时直接把这次数据写卡，不用再按 Save。
  这个开关**存 NVS（`cfg`/`autosave`），重启后保持**
- 录到 0 字节时不会静默——会提示 `auto-save: no data captured`，
  免得你以为存了其实没存
- 缓冲放 **PSRAM，2 MB**（约 8 分钟的 50Hz 数据）；边收边写 SD 会卡住采样路径，所以先存内存
- 溢出会截断，日志里标 `TRUNCATED`
- 写文件在独立任务里做（挂载 + 写要几十到几百毫秒），不卡 LVGL
- 没插卡 → 提示 `SD card not found`；没录到数据 → 提示 `nothing recorded`

**在 PC 上读（两种都行）**：

1. **取卡插读卡器** —— 标准 FAT32 纯文本，零依赖
2. **插 USB OTG 口** —— 板子直接变成一个 U 盘（`esp_tinyusb` 的 MSC），
   PC 上出现盘符，里面就是 `dyno_*.txt`

#### USB U 盘（MSC）怎么做到不打架

FAT 文件系统和 USB MSC 都要独占整张卡。解法是用 **esp_tinyusb 3.x 的 MSC 托管**：
它自己维护"存储归属"，插拔时自动切换。

```
PC 没插   → 归属 APP：固件可以 fopen("/sdcard/xxx")
插上 OTG  → 自动卸载应用侧 FAT，整块卡暴露成 U 盘
拔掉      → 自动还给 APP
```

初始化顺序（缺一不可）：

1. SDMMC host + slot + card（这块板还要开片内 LDO，`ldo_chan_id = 4`）
2. `tinyusb_msc_install_driver()` —— MSC 类驱动
3. `tinyusb_driver_install()` —— TinyUSB 协议栈
4. `tinyusb_msc_new_storage_sdmmc()` —— 绑介质 + 挂 FAT 到 `/sdcard`

**注意：不要再调 `bsp_sdcard_mount()`**（那是自己挂 FAT，会和 MSC 抢）。
`recorder_save()` 现在只检查 `sd_storage_ready()` / `sd_storage_pc_owns()`。

PC 占着卡的时候按 Save，会提示 `PC is using the card - unplug USB`——这是预期行为，
不是 bug。拔掉 OTG 线后自动恢复，再按 Save 就行。

代码在 `main/sd_storage.c`，需要 `CONFIG_TINYUSB_MSC_ENABLED=y`（已写进 sdkconfig.defaults）。

### 性能

- 屏 800×480，`LV_DEF_REFR_PERIOD=15`

#### 曲线刷新率：从 10Hz 提到 50Hz

以前曲线最多 10fps，原因**不在渲染，在取数**：

- UI 定时器 100ms 一次，**每次只推 1 个点**
- 仪器是 50Hz，等于被 5:1 抽稀，曲线看起来一顿一顿的

改法：

1. `thrust_data.c` 加了个 **256 条的环形缓冲**，每来一个样本就入队
2. UI 定时器改成 **20ms（50Hz）**，每次 `thrust_data_drain()` 把攒下的点**全部推上去**
   （正常每批 1 个；偶发卡顿后一批 2~3 个，一次补齐，时间轴不会错）

写入走 `portENTER_CRITICAL`（生产者有两个：UART 任务和网络任务），
读取只有 UI 一个消费者。

注意：图表 `point_count=300`，50Hz 下就是 **6 秒**历史（之前 10Hz 是 30 秒）。
想要更长就把 `ui_thrust.c` 里的 `lv_chart_set_point_count` 调大，代价是每帧重绘量线性增长。

#### 为什么旋转页面的动画会卡（实测对照）

同一个监视器，两个页面对比：

| 场景 | fps | CPU |
|---|---|---|
| **自检页**（未旋转）整页淡入 + 8 行滑入 + 色块弹出 | **57** | 33% |
| 同上，动画尾声 | 56 | 15% |
| 同上 | 55 | 7% |
| 界面静止 | 0~1 | 1% |
| **设置页**（旋转容器）同样的 opa 淡入 | 个位数 | — |

57fps 正好卡在 `LV_DEF_REFR_PERIOD=15ms`（约 66fps）附近 —— 说明**未旋转的动画是被刷新周期限速，
不是被算力限速**。所以问题不在 P4 的绘图能力。

原因：适配层的 PPA 只注册了两种操作

```c
ppa_client_config_t blend_cfg = {.oper_type = PPA_OPERATION_BLEND};
ppa_client_config_t fill_cfg  = {.oper_type = PPA_OPERATION_FILL};
```

**只加速填充和混合，不加速变换**。带 `transform_rotation` 的对象，LVGL 必须：

1. 把整棵子树重新渲染到一个 **ARGB8888 临时层**（480×800 = 1.5 MB）
2. 把这一层**逐像素逆向映射 + 双线性采样**贴到屏幕（纯软件）
3. 每帧层都要重分配/重渲染 —— 变换变了就没有局部刷新可言

带宽账：层写 1.5 MB + 采样读 1.5 MB + 目标写 0.375 MB ≈ **3.4 MB/帧**。

**想让旋转页面也丝滑**，只有一条路：绕过 LVGL 的软件变换，自己用
`PPA_OPERATION_SRM`（缩放-旋转-镜像）把整页当一张图搬过去。这是新功能，不是配置问题。

#### 屏幕角落的 FPS/CPU 是真数据（自己算的）

**LVGL 自带的 perf monitor 两个数都是假的，已关掉**：

- 它的 "CPU" 是 LVGL 任务自己的占用指标。实测显示 100% 时，系统其实 95% 空闲。
- 它的 "FPS" 数的是 `LV_EVENT_REFR_READY` —— 那个事件**每个刷新周期都发**，
  哪怕这一帧什么都没重绘，所以静止界面也恒显示 66fps。

换成 `cpu_monitor.c` 自己算：

| 指标 | 算法 |
|---|---|
| FPS | 数 `LV_EVENT_RENDER_READY`（只有真的渲染完才发） |
| CPU | `100 - 空闲时间 /（经过时间 × 核数）`，空闲时间由 `uxTaskGetSystemState` 取 `IDLE0`/`IDLE1` 的运行微秒数 |

实测（推力页曲线 10Hz 刷新）：

```
cpu_mon: fps=1  cpu=1%  (idle 99%)    刚开机，界面静止
cpu_mon: fps=12 cpu=11% (idle 89%)    自检 / 建界面
cpu_mon: fps=10 cpu=2%  (idle 98%)    曲线在跑，fps 正好 10
```

两个坑：
- **核数要除对**。`idle` 是所有核的空闲时间之和，除的是「经过时间 × 核数」；
  只除经过时间的话，一核满载一核闲着会被算成 0%（数值被截断在 100% 空闲）。
- `ulRunTimeCounter` 单位是**微秒**（IDF 的实现），不是 tick，别按 tick 换算。

### 外设实测（2026-11-29）

#### 板上有哪些 I2C 设备

扫描结果（`hw_probe.c`）：

```
0x14  GT911 触摸（复位后可能换成 0x5D）
0x18  ES8311 音频编解码
0x40  ES7210 麦克风 ADC
```

**没有充电管理 IC**。第一次扫描时出现过 0x2F / 0x4B / 0x71 三个"未知设备"，
重扫就没了 —— 那是上电瞬间的误应答，不是真设备。

#### 喇叭（蜂鸣）

走 ES8311 + I2S（SCLK=12 MCLK=13 LCLK=10 DOUT=9 DSIN=11），需要接 8Ω 喇叭到 GH1.25 座子。

**自检全过时播一声"对焦确认"音**（模仿相机合焦）：

```
120ms 静音（预热）
70ms  2.8 kHz
60ms  静音
90ms  3.1 kHz
150ms 静音（收尾）
```

两端 4ms 淡入淡出防爆音。代码在 `hw_probe.c` 的 `hw_beep_focus()`，
由 `ui_selftest.c` 在 `ALL PASS` 时启动独立任务调用 —— 开关 codec 要花 200 多毫秒，
不能放在 LVGL 任务里。

**两头的静音不能省**：一开始直接播 55ms 的音，听起来像"被截断"——
开头是 codec 刚打开、DAC/功放还在建立，第一声的头被吃掉；
结尾是写完立刻 `close`，I2S DMA 里剩的还没放出来。

基础用法：

```c
bsp_audio_init(NULL);
esp_codec_dev_handle_t spk = bsp_audio_codec_speaker_init();
esp_codec_dev_open(spk, &(esp_codec_dev_sample_info_t){ 22050, 1, 16 });
esp_codec_dev_write(spk, buf, len);
```

#### 电池电压

**`BAT_ADC` = GPIO20**，外部 3:1 分压。GPIO20 不在 40PIN 排座上，是板内走线。

```c
adc_oneshot_io_to_channel(20, &unit, &ch);
adc_cali_create_scheme_curve_fitting(...);   // P4 用曲线拟合，不是直线拟合
```

读数 3.90 V，万用表 3.859 V，差 0.05 V。

**踩过的坑**：一开始没开 ADC 校准，用 `raw × 3.3 / 4095` 算，引脚电压只有 1.024 V
（实际 1.295 V，**差 26%**），于是反推出一个 3.77 的"分压比"去凑。校准一开，
3.0 就对了。**分压比错了先怀疑 ADC 换算，别急着改电阻比。**

#### 充电状态

没有充电 IC，也没有 STAT 引脚，**只能从电压猜**。实测：

| 状态 | 电压 |
|---|---|
| 插 USB（充电中） | 3.90 ~ 3.95 V |
| 拔掉（电池供电） | 3.60 V 左右 |

判定逻辑（`cpu_monitor.c`）：

```c
if (state == 0)              state = (vbat >= 3.80f) ? 充电 : 电池;   // 必须先给结果
else if (vbat > 3.82f)       state = 充电;
else if (vbat < 3.74f)       state = 电池;
// 3.74~3.82 死区保持，防抖
```

**两个坑**：

1. 先试过"跳变检测"（1 秒内变化 >0.15V）—— 失败。插拔时整板可能掉电重启、状态清零，
   而且拔掉 USB 后 CH343 也断电，串口日志直接断掉，看不到现场。
2. 改成纯迟滞后**拔掉一直显示 `?`** —— 因为拔电后电压落在死区里，
   而"死区保持原状态"遇到初始的"未知"就永远出不来。
   所以**首次判定必须一刀切**，之后才迟滞。

**局限**：电池充满后（4.1~4.2V）即使靠电池供电也会被误判成"充电中"。
要精确判断得找 STAT 引脚，或者用带电量计的充电 IC —— 这块板都没有。

### Wi-Fi 串口链路（推力计无线接入）

推力计可以不直接接 P4，而是接在另一块 ESP32 上，由它把串口字节通过 Wi-Fi 转发过来：

```
[推力计] --UART--> [发送侧 ESP32] --UDP--> [P4 :3333]   数据
[推力计] <--UART-- [发送侧 ESP32] <--UDP-- [P4]         命令
```

#### 判定规则（按网络名自动切换）

| 情况 | 行为 |
|---|---|
| 连上的 Wi-Fi 名称**以 `YUTP` 开头**，且最近 3 秒收到过包 | 走**无线** |
| 没连 Wi-Fi / 连的是别的网络 | 走**有线串口** |
| 之前走无线，但超过 3 秒没包了 | 自动**退回有线** |

前缀定义在 `net_link.c` 的 `NET_LINK_SSID_PREFIX`，改一行即可。
**收到但名称不合格的包会被直接丢弃** —— 所以连着别的网、同时又插着线，不会串数据。

#### 端口与发现流程

| 端口 | 谁在听 | 用途 |
|---|---|---|
| **3333** | P4 | 接收发送端发来的串口字节 |
| **3334** | 发送端 | 接收 P4 发来的命令 |

发送端**不知道 P4 的 IP**（它开热点，P4 是客户端），所以：

1. P4 首次发命令时还没有对端地址 → **广播**到 `255.255.255.255:3334`
2. 发送端收到命令，开始发数据 → P4 从收到的包里**学到对端地址**
3. 之后命令直接单播，不再广播

所以发送端只要广播发数据、监听 3334 就行，完全不用配 IP。

#### 为什么用 UDP 不用 TCP

- 不用建连接、不用维护重连状态机，发送端逻辑极简（MicroPython 一百多行）
- 50Hz 遥测流，丢一两个包无所谓，下一包就补上
- 地址可以自动学，甚至广播

#### 两个把闭环卡住的 bug（都已修）

1. **广播发错了端口**。第一次发命令时用了 `3333`（P4 自己的监听端口），
   而发送端听的是 `3334` —— 命令发出去了但没人收。
   日志里是 `sent via broadcast` + `START -> ESP_OK`，看起来一切正常，但对面没反应。
2. **重连把进行中的连接打断**。重试任务只跳过了 `CONNECTED`，没跳过 `CONNECTING`，
   于是每 10 秒调一次 `connect()` 中止握手，表现为持续的 `reason=6/8` 断连抖动。

#### 实测（2026-11-29，MicroPython 发送端）

```
I (8029)  wifi_mgr: got ip: 192.168.4.2          P4 自动连上 YUTP 开放热点
I (8978)  net_link: sent via broadcast :3334     不知道对端，广播命令
I (8978)  thrust: sent via wifi: "1"             START
I (9025)  net_link: sender: 192.168.4.1:3334     收到数据，学会对端
I (13106) thrust: sent via wifi: "0"             STOP
I (21942) thrust: sent via wifi: "2"             Reset
```

屏上：START 曲线开始动，STOP 立刻停。

**自动连接**：没保存凭据时会自动尝试连开放热点 `YUTP`；连上后把 SSID 存进 NVS，
以后开机能直接连；AP 后开机也没关系，每 10 秒重试一次。

#### 发送端

- [sender-esp32/micropython/main.py](D:\ESP32\p4-thrust\sender-esp32\micropython\main.py)
  —— **已实测可用**（ESP32-S3 N16R8 + MicroPython 1.29）
- [sender-esp32/main.c](D:\ESP32\p4-thrust\sender-esp32\main.c) —— ESP-IDF 版本，**未在真机编译验证**

MicroPython 版有个 `TEST_MODE`：不接推力计也能自己造数据（每 200ms 一行），
而且**响应 START/STOP**，可以先把整条链路验通再接真机。

#### 关键实现

- `net_link.c`：UDP socket 绑 3333，`recvfrom` 后先查 `net_link_ssid_ok()`，
  合格才喂给 `thrust_data_feed_net()`
- 解析路径和 UART **完全共用**，曲线/自检/日志不用改
- `thrust_meter_send()`：`net_link_active()` 为真走无线，否则走本地 UART（失败也回落）
- **凭据持久化**：连上拿到 IP 后把 SSID/密码存进 NVS，下次开机自动连 ——
  否则每次重启都要手动去设置页连一次，"SSID 合格就用无线"就没意义了

#### 怎么测（等 YUTP 网络就绪后）

**最快：电脑直接发 UDP**

```python
import socket, time
s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
for i in range(8):
    s.sendto(("Time=%.2f Thrust=%.2f Throttle=%.1f Power=%.1f Voltage=11.8 Current=5.0\r"
              % (1.0+i*0.1, 5+i*0.5, 40+i*6, 55+i*10)).encode(),
             ("<P4的IP>", 3333))
    time.sleep(0.1)
```

屏上应该立刻出曲线；日志里能看到 `sender: x.x.x.x:port` 和 `thrust: t=... T=...`。

**完整：用发送侧板子**（[sender-esp32](D:\ESP32\p4-thrust\sender-esp32)）

#### 已验证 / 未验证

- ✅ **TCP 版本**已双向验证（电脑当发送端）：收数据出曲线、发命令能收到 `1\r`/`0\r`/`3\r`
- ✅ Wi-Fi 连接流程（设置页密码键盘 → 连接 → 拿到 IP）
- ⏳ **UDP + SSID 判定**：代码就绪，等 `YUTP*` 网络建好再联调
- ⏳ `sender-esp32` 未在真机编译过（手上只有一块 P4）

### 实测验证过的协议（真机）

推力计约 **50Hz** 持续输出数据行；以下是抓到的原始回复，可作为协议参考：

```
sent: "4"
rx: "Checking......"
rx: "--- Variable Settings ---"
rx: "1. AD7190 Sensitivity: 6936.23"     ← 解析器抓成 var1
rx: "2. PWM Min (us): 1000"
rx: "3. PWM Max (us): 2000"
rx: "4. INA228 Max Current: 100"
rx: "5. INA228 R_Shunt (Ohm): 0.00025"
rx: "Type index (1-5) to edit, or 's' to exit."

sent: "1"
rx: "[1] Selected. Input new value and PRESS ENTER:"
rx: "> "
rx: "Value empty. Try again:"        ← 菜单自己的空行提示，不是我们的错

sent: "6936.23"                      ← 隔 400ms 再发
rx: "> 6936.23"
rx: "Saved: 6936.23"                 ← 写入成功

sent: "s"
rx: "Exiting settings..."
rx: "System Ready. CMD: '1'=Start, '0'=Stop, '2'=Reset, '3'=Tare, '4'=Settings"
```

要点：
- 行尾只发 `\r`（多发 `\n` 会留空行，导致 `Value empty`）
- **序号和值之间要隔一会儿再发**。实测值是在发完序号 742ms 后送进去才被接受，
  所以界面里用 400ms 延时分两次发。
- 写值前后不要紧贴着发，否则被当成空行吃掉。

### 已跑通的部分

| 功能 | 状态 | 证据 |
|---|---|---|
| 显示 800×480 | ✅ | `display 800x480 ready`，屏上正常 |
| 触摸 | ✅ | 点 START 变 STOP，位置准确 |
| 收数据 | ✅ | 6 秒 298 个样本（约 50Hz），`U=16.41V` |
| START / STOP | ✅ | 发 `1` 后开始出数据，发 `0` 停止 |
| 设置菜单读取 | ✅ | 5 个变量全部解析正确 |
| Set 写值 | ✅ | 回 `Saved: 6936.23` |
| Tare | 代码就绪 | 发 `3`，路径与其它命令相同，未单独演练 |

### 构建 / 烧录

```powershell
. 'C:\Espressif\tools\Microsoft.v6.1.1.PowerShell_profile.ps1'
cd D:\ESP32\p4-thrust
idf.py build
idf.py -p COM8 flash monitor
```

或者直接脚本化：

```powershell
& 'D:\Espressif\tools\python\v6.1.1\venv\Scripts\python.exe' -m esptool `
  --chip esp32p4 -p COM8 -b 460800 write-flash `
  0x2000 build\bootloader\bootloader.bin `
  0x8000 build\partition_table\partition-table.bin `
  0x10000 build\p4_thrust.bin
```

### 待办

- [x] 接上推力计实测串口收数 / START-STOP / Set 写值
- [x] 40PIN 排座定义页（现在是竖屏设置页里的一个标签）
- [x] 曲线选择（最多两条，超了踢最早）
- [x] 竖屏设置页 + 背光缓动过场
- [x] Wi-Fi（经 C6 协处理器）：扫描已实测，列表正常
- [x] Wi-Fi **连接**实测（密码键盘 → 连接 → 拿到 192.168.3.184）
- [x] Wi-Fi 串口链路：**UDP + SSID 判定已闭环实测**（START/STOP/Reset 全通）
- [x] Wi-Fi 凭据持久化（连上后存 NVS，开机自动连）
- [x] MicroPython 发送端实测可用（含 TEST_MODE 假数据）
- [ ] 接真推力计到发送端（现在用的是 TEST_MODE 假数据）
- [ ] `sender-esp32` 的 ESP-IDF 版本在真机编译（MicroPython 版已验证）
- [ ] Tare 单独演练（代码就绪，命令路径已验证）
- [ ] 大屏更适合做数据记录：SD 卡（SDIO 3.0）存 CSV
- [ ] 电池 + POWER 键的现场用法（板载 3.7V 充放电）
- [ ] C6 上的 hosted 固件版本较老（主机 2.13.0 / 从机 0.0.0），只报警告不影响功能；
      要消警告需要单独刷 C6 固件
- [ ] 诊断开关：`main.c` 里 `DIAG_SELFTEST` / `DIAG_METER_PROBE` / `DIAG_SET_TEST` / `DIAG_CPU_STATS`，
      默认全 0。**自测（回环）开着时不要接推力计**——它会往 TX 发假数据，把推力计带进设置菜单。

### 坑的完整记录

| 现象 | 原因 | 修法 |
|---|---|---|
| 日志自激滚雪球 | 排座 7/9 号是 UART0 控制台脚，UART1 接上去把自己的日志读回来 | 换到 GPIO21/22 + 解析层过滤 `I (`/`W (` 开头的行 |
| 同样自激 | stdin 在 P4 上也会听到本机 TX | 整段去掉 stdin 读取 |
| 点哪都不对 | BSP 只转画面不转触摸坐标 | `esp_lv_adapter_set_touch_callbacks` + `custom_touch_read` 手动变换 |
| 触摸差 180° | 我按顺时针推的公式错了 | 实测标定：`x = py; y = 479 - px` |
| 推力计不出数 | 开机回环自测把假数据发给了它，把它带进设置菜单 | 自测默认关闭 |
| 屏上显示 CPU 100% | LVGL 自己的指标，不是系统占用 | 忽略；真实占用 1% |

### 曲线帧率实测（2026-11-29）

改之前：~10 fps（UI 定时器 100ms 且每拍只推 1 个点，50Hz 数据被 5:1 抽稀）。

改之后：**稳定 45 fps**。

比数据源的 50Hz 略低是正常的 —— `LV_DEF_REFR_PERIOD=15ms` 上限 66fps，
再扣掉每帧曲线重绘的耗时和定时器抖动，45 已经是这条链路的实际天花板。
再想往上就得减点（`point_count`）、或者把曲线改成"只画新增线段"，
那就不是调参数能解决的了。

---

## 三、STM32F407 推力采集板

> 工程还原细节（CubeIDE 构建配置、引脚分配、代码入口）见
> [firmware/stm32-pocket-dyno/固件还原说明.md](firmware/stm32-pocket-dyno/固件还原说明.md)。

### 技术特点

| 特点 | 说明 |
| --- | --- |
| **24 位称重** | AD7190 Σ-Δ ADC（SPI1，模式 3），配灵敏度换算成牛顿，上电自动取**八点平均**做基线 |
| **功率计量** | INA228（I2C1 @0x40，400 kHz），直接读电压/电流/功率，无需自己换算 |
| **油门脉宽测量** | TIM1 输入捕获（PE9），**1 μs 分辨率**，按 PWM 上下限换算成 0~100 % |
| **双路等价接口** | USART1（115200 8N1）和 USB CDC（0483:5740）**同时输出遥测、同时接收命令**，任选一个用 |
| **非阻塞发送** | UART 侧 2 KB 环形缓冲 + DMA；USB 队列满时**跳过**放不下的消息，不阻塞采样 |
| **两者互不拖累** | USB 断开或主机暂停读取时，UART 照常工作；USB 重新枚举会清空队列，采集继续 |
| **20 ms 采样节拍** | 主循环按 20 ms 尝试采样（约 50 Hz），实际速率受 ADC 就绪和通信耗时影响 |
| **运行时去皮** | `3` 去皮，八点平均后把当前零点写成基线，不影响已存数据 |
| **参数可调** | 灵敏度、PWM 上下限、电流量程、分流电阻都能在设置菜单里改（**仅存 RAM**，断电复位） |
| **单字节命令** | 不需要回车、不需要换行，收到即执行 |

---

### 硬件接口

| 板级接口 | 用途 |
| --- | --- |
| **PB6 / PB7** | I2C1 SCL / SDA，400 kHz，INA228 七位地址 0x40 |
| **PA4 / PA5 / PA6 / PA7** | AD7190 片选 / SPI1 SCK / MISO / MOSI，模式 3 |
| **PE9** | TIM1 输入捕获，测油门脉宽，1 μs 计数分辨率 |
| **PA9 / PA10** | USART1 TX / RX，115200 8N1 |
| **PA11 / PA12** | USB FS DM / DP，CDC 虚拟串口 `0483:5740` |
| **PA0 / PB2** | 采集开关按键 / 采集状态指示灯 |

---

### 串口协议

#### 遥测（约 50 Hz，`\r\n` 结尾）

```
Time= 0.001 Thrust= 0.000 Throttle= 0.0 Power= 0.24 Voltage= 16.39 Current= 0.01
```

字段：`Time`（秒）、`Thrust`（N）、`Throttle`（%）、`Power`（W）、`Voltage`（V）、`Current`（A）。

#### 命令（单字节，不需要回车）

| 字符 | 作用 |
| --- | --- |
| `1` | 开始采集 |
| `0` | 停止采集 |
| `2` | 复位（计时归零） |
| `3` | 去皮（Tare） |
| `4` 或 `s` | 进入 / 退出设置菜单 |

#### 设置菜单

发送 `4` 或 `s` 进入，按提示输入**序号**再输入**数值**（约 400 ms 间隔）：

```
--- Variable Settings ---
Type index (1-x) to edit:
[1] Selected. Input new value and PRESS ENTER:
Value empty. Try again:        ← 空值会要求重输
```

可调项：**灵敏度、PWM 上下限、电流量程、分流电阻**。
修改**只保存在 RAM**，断电即恢复默认——这是有意的，避免误改标定值后无法回滚。

再次发送 `s` 退出菜单，回到 `System Ready. CMD: '1'=Start ...` 状态。

> ⚠️ **处于设置菜单时，`1` 表示"选中菜单第 1 项"**，不会开始采集。
> 按 START 没反应时先发 `s` 退出菜单——这是实际调试中最容易踩的坑。

---

### 使用说明

#### 1. 连接

两种方式任选，效果等价：

- **USB**：数据线接到 PA11/PA12 对应的原生 USB FS 口，PC 枚举出一个虚拟串口（`0483:5740`）
- **UART**：PA9/PA10 接 USB-TTL，115200 8N1

#### 2. 上电

```
==== Pocket Dyno System V2.1 (Configurable) ====
System Ready. CMD: '1'=Start, '0'=Stop, '2'=Reset, '3'=Tare, '4'/'s'=Settings
```

此时**不会自动开始采集**，OSD 处于待机。

#### 3. 一次典型测试

```
1. 装桨 / 装被测件，确认推力零点            → 发 '3' 去皮
2. 发 '1' 开始采集                          → 开始以约 50 Hz 输出遥测
3. 推油门（或由上位机给 PWM 信号）
4. 发 '0' 停止
5. 用 P4 终端的 Save / 上位机导出保存数据
```

板上 **PA0 按键**也能触采集开关，**PB2 灯**指示当前采集状态。

#### 4. 接上位机（PC 网页）

打开 `index.html` → 选波特率 → 连接串口 → 开始记录。
遥测格式完全兼容，曲线、导出、分析都能直接用。

#### 5. 接 P4 显示终端

两种接法：

- **有线**：P4 的 GPIO21/22 接 PA9/PA10，P4 自动识别
- **无线**：ESP32-S3 串口桥接 PA9/PA10，P4 连 `YUTP` 热点

#### 6. 常见问题

| 现象 | 处理 |
| --- | --- |
| 发 `1` 不回数据 | 大概率在设置菜单里，发 `s` 退出后重试 |
| 推力读数偏高/偏低 | 检查灵敏度设置（发 `4` 进入菜单）；确认 AD7190 接线和片选 |
| 电压电流不对 | 核对 INA228 的分流电阻和电流量程设置 |
| 改了参数重启又变回 | 正常，设置只存 RAM |
| USB 没反应但 UART 正常 | USB 队列满时会跳过新消息，重新插拔枚举一次 |

---

### 编译与烧录

- 工程：**STM32CubeIDE 1.19.0**，HAL 库 STM32CubeF4 **V1.28.3**
- 打开 `Pocket Dyno System.ioc` 同目录的 `.project`，或 Import 为 Existing Project
- 产物：`Pocket Dyno System.elf` / `dyno.bin`，Flash 起始地址 **0x08000000**
- 生成代码：在 CubeIDE 里打开 `.ioc` → Project → Generate Code → Build Project
  （时钟、引脚、DMA、中断、CDC 类都由配置生成；业务入口在 `USER CODE` 区）

#### 代码结构

| 文件 | 职责 |
| --- | --- |
| `Core/Src/main.c` | 时钟、HSE、USB 时钟初始化 |
| `Core/Src/gpio.c` `dma.c` `tim.c` `spi.c` `i2c.c` `usart.c` | 由 `.ioc` 生成 |
| `Core/Src/board.c` | 启动捕获、脉宽计算 |
| `Core/Src/ad7190.c` `ina228.c` | 传感器寄存器收发、量程、校准、换算 |
| `Core/Src/dyno.c` | 启动校准、设置菜单、去皮、采集调度、遥测文本格式 |
| `Core/Src/serial.c` | USART1 中断接收 + DMA 发送 + 2 KB 环形缓冲 |
| `USB_DEVICE/App/usbd_cdc_if.c` | USB CDC 双向收发 |

两个接口共用**同一套命令解释器**，菜单和遥测同时输出到两边。

---

### 与上位机的命令差异

上位机（`index.html`）发的是**油门值**：

```
T=45.0\n
```

本固件只实现**单字节命令**（`1`/`0`/`2`/`3`/`4`/`s`）。

- **数据方向双向兼容** —— 上位机和 P4 都能正常收曲线
- **控制方向不兼容** —— 上位机拖油门发的 `T=45.0` 本固件不认识

本固件设计上是由 **TIM1 输入捕获（PE9）** 直接量外部 PWM 脉宽来得到油门，
而不是软件下发油门值。如果要用上位机直接控油门，需要在 `dyno.c` 的命令解析里
增加 `T=` 指令。

---

### 已知限制

- 设置只存 RAM，断电复位
- 采样是"每 20 ms 尝试一次"，不是硬实时；实际速率受 ADC 就绪与通信耗时影响
- 串口中断只缓存命令，复位/去皮在主循环执行——**忙时指令响应会有延迟**
- INA228 初始化遇到寄存器写错误会报失败
- 编译产物需在真机（板上枚举、已知砝码、脉宽输入、串口记录）上进一步核对

## 致谢与许可

MCP/ASPEP 协议格式参考 STMicroelectronics MCSDK 6.x 生成源码(`aspep.c`、`mcp.c`、`mcpa.c`、`register_interface.c`)的公开实现;本工具为独立编写的上位机,不包含 ST 源码。License 待定(建议 MIT,按需修改)。
