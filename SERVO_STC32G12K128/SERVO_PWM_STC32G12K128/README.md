# STC32G12K128 舵机扩展板 V1.0

舵机扩展板支持 Keil C251 和 Linux 原生 MCS‑251 构建。STC32G12K128 的 UART4 接收 ESP32-S3 UART1 发来的 JSON 命令，板上 USB-C 也提供 USB CDC 虚拟串口。两个入口共用同一套 JSON 命令和四路 50 Hz PWM 设定，回复从收到命令的接口发出。

## 接线

| 扩展板 H6 | STC32G12K128 | ESP32-S3 V2.1 |
| --- | --- | --- |
| 3 RXD | P0.2 / RXD4 | GPIO43 / UART1 TX |
| 4 TXD | P0.3 / TXD4，经板上分压 | GPIO44 / UART1 RX |
| 5 GND | GND | GND |
| 1、2 VBAT | 扩展板电源输入 | 按板级供电设计接线 |
| 6 NC | 空脚 | 悬空 |

USB-C 朝下时，顶部四个 PWM 接头按下表从左到右排列。[舵机板布局图](<../截图 2026-11-24 22-37-20.png>)

| 板上顺序 | 丝印 | JSON 通道 | 使能位 | 接头 | ESP32 默认用途 |
| --- | --- | --- | --- | --- | --- |
| 最左 | P23 | `ch4_us` | bit 3 | H4 | 左手 |
| 左二 | P22 | `ch3_us` | bit 2 | H3 | 右手 |
| 右二 | P21 | `ch2_us` | bit 1 | H1 | 左脚 |
| 最右 | P20 | `ch1_us` | bit 0 | H2 | 右脚 |

图中每组从左到右为 PWM 信号、+5 V、GND，对应接头 3、2、1 脚。禁止输出后 PWM 信号为低，舵机接头仍由 5 V 电源供电。固件运行时 RUN_LED1 常亮。UART4 或 USB CDC 收到有效的 `set` 指令时，RUN_LED1 闪烁，指令结束后恢复常亮。`get` 查询保持当前灯态。

## STC 编译与烧录

复制舵机子工程时保留整个目录结构。Keil 工程及已打开文件以 `servo_pwm.uvproj`
所在目录为基准。复制后从新目录打开工程，重新编译生成 MAP、LST 和固件。

1. 用包含 STC 器件支持的 Keil µVision / C251 打开 `servo_pwm.uvproj`，执行 Build，生成 `build/servo_pwm.hex`。
2. 用 STC-ISP 选择 `STC32G12K128`，内部 IRC 设为 **24.000 MHz**，加载该 HEX。使用 USB ISP 时，按住板上 SW1（P3.2）并给扩展板重新上电，等 STC-ISP 识别到 USB Writer 后松开 SW1，再开始下载。
3. 烧录后通过 USB CDC 或 H6 发送下方 `get` 报文。复位后应读到四路 1500 µs、`enable_mask:0`。

## Linux 原生编译和下载

`stc.py` 面向这块 **STC32G12K128** 扩展板，编译使用开源 SDCC MCS‑251 分支。STC 官方 2022-11-11 USB CDC 示例源码位于工程内的 `native/stc_cdc_demo/`。构建时会在临时目录适配示例，生成 `build/native/servo_pwm.hex`、MAP 和日志。[SDCC MCS‑251 项目](https://github.com/gevico/sdcc-c251)

```bash
cd SERVO_STC32G12K128/SERVO_PWM_STC32G12K128
./build-native.sh
```

编译器可放到工程的 `build/sdcc-c251/`，也可用 `./build-native.sh --sdcc /实际路径/bin/sdcc` 指定。另一台 Ubuntu 主机可按以下方式构建已验证的编译器版本。

```bash
sudo apt install build-essential git bison flex libboost-dev libreadline-dev texinfo zlib1g-dev
stc_project="$PWD"
stc_sdcc_src=$(mktemp -d /tmp/servo-sdcc-source.XXXXXX)
git -C "$stc_sdcc_src" init
git -C "$stc_sdcc_src" fetch --depth 1 https://github.com/gevico/sdcc-c251.git 912a589d4080c9cd5c5c1faf871c62dd5023580d
git -C "$stc_sdcc_src" checkout --detach FETCH_HEAD
mkdir "$stc_sdcc_src/build"
cd "$stc_sdcc_src/build"
mapfile -t disabled_ports < <(../configure --help |
    sed -nE 's/^ *--disable-([^ ]+)-port .*/\1/p' |
    awk '$0 !~ /^(mcs51|mcs251)$/ {print "--disable-" $0 "-port"}')
CFLAGS=-std=gnu17 ../configure --enable-mcs251-port --disable-ucsim --disable-sdcdb \
    --disable-non-free --prefix="$stc_project/build/sdcc-c251" "${disabled_ports[@]}"
make -j4
make install
cd "$stc_project"
./build-native.sh
```

安装下载依赖后，先运行 `./flash-native.sh`。它会等待 USB Writer，发现后自动开始烧录。首次下载或板上固件不支持 CDC 进入 ISP 时，按住 SW1 给扩展板重新上电，识别后松开 SW1。默认等待 60 秒，可用 `--wait-timeout 120` 延长、用 `--wait-timeout 0` 立即检查，或按 Ctrl+C 退出。

```bash
sudo apt install python3-hid python3-serial
./flash-native.sh
```

批量烧录时加 `--loop`。每轮写入完成后，换上下一块板，按住 SW1 重新上电即可。同一个 USB Writer 连接只尝试一次，写入失败时拔下该板即可继续。默认持续等待换板，按 Ctrl+C 结束并查看完成和失败次数。需要限制每轮等待时可加 `--wait-timeout 120`。

```bash
./flash-native.sh --loop
./flash-native.sh --loop /path/to/firmware.hex
```

已经运行支持 `@STCISP#` 的 CDC 固件时，可以用 `flash-cdc.sh` 直接下载。默认使用 `/dev/ttyACM0` 和 `build/native/servo_pwm.hex`。

```bash
./flash-cdc.sh
./flash-cdc.sh --port /dev/ttyACM1 /path/to/firmware.hex
```

工具会通过 CDC 发送进入 ISP 的命令，只跟踪同一 USB 端口重新出现的 HID Writer，再写入 HEX。`./probe-native.sh --port /dev/ttyACM0` 可验证 CDC 切换并识别芯片。若需要仅切换模式，可以用 `./boot-isp.sh /dev/ttyACM0`。一次操作只能指定 `--port` 或 `--path` 其中之一。Linux 原生固件已在 ISP 7.4.2U、IRC 24 MHz 的 STC32G12K128 上验证 CDC 切换。旧固件若切换超时，先用 SW1 进入 HID 并写入新版固件一次。[STC32G 技术手册，USB 不停电下载](https://stcmicro.com/datasheet/stc32g-cn.pdf#page=130)

`probe-native.sh` 识别芯片和当前 IRC。`flash-native.sh` 默认烧录 `build/native/servo_pwm.hex`，也可传入其他 HEX 路径。工具在擦除程序区前检查 HEX 校验、代码地址和芯片型号，并校验每个 64 字节写入块及写入结束应答。ISP 7.4.xU 的 IRC 未设定或偏离 24 MHz 时，工具读取芯片的 24 MHz 出厂校准值，在烧录时自动写入并检查应答。若读不到受支持的校准值，工具会在擦除前退出，可用 AiCube-ISP 设定 24 MHz。写入完成后，可通过 CDC 发送 `{"id":1,"cmd":"get"}` 确认应用已启动。[STC 实验箱手册，USB ISP 预置频率](https://stcmicro.com/pdf/stc32g12k128box-v9.4.pdf#page=5)

ISP 7.4.2U 实板已验证从 IRC 未设定烧录并复位后回读 `24.000 MHz`，应用重新枚举为 CDC 并响应 `get`。ISP 7.4.6U 实板已验证在 IRC 预先设为 24 MHz 时的固件写入和 CDC 枚举。

这些脚本默认使用 `/usr/bin/python3`，可读取 Ubuntu 系统安装的 Python 包，也可通过 `STC_PYTHON` 指定虚拟环境的 Python。用 `--help` 查看各脚本接收的参数。

系统能看到 STC USB Writer（`34bf:1001`）但当前桌面用户缺少读写权限时，探测和烧录脚本会请求一次系统管理员授权，安装 `70-stc-usb-writer.rules`，刷新当前下载器并自动重试。规则同时支持 libusb 和 hidraw。授权后工具仍以普通用户运行，后续插入同类下载器可直接使用。连接多个 Writer 时，用 `./probe-native.sh --path PATH` 和 `./flash-native.sh --path PATH` 指定枚举到的 HID 路径。

## 在 Linux 上使用 Wine 编译 Keil 工程

在 Wine 中安装 Keil µVision / C251，并用 STC 下载工具在同一个 Wine 环境里添加 `STC32G12K128 Series` 器件。工程链接了参考程序使用的 `stc_usb_cdc_32.LIB`，编译需要可用于该工程的 C251 许可。脚本会在当前 Wine 前缀中查找 Keil C251，从 ASCII 路径启动 Keil，并把 HEX 和日志放到工程的 `build/`。[Keil C251 下载](https://www.keil.com/download/product/) · [Keil 命令行参数](https://www.keil.com/support/man/docs/uv4cl/uv4cl_commandline.htm)

```bash
cd SERVO_STC32G12K128/SERVO_PWM_STC32G12K128
./build-linux.sh
```

默认查找 `$HOME/.wine`。使用单独的 Wine 前缀时，在安装和编译命令中使用同一个 `WINEPREFIX`。也可运行 `./build-linux.sh "/实际安装目录/UV4/UV4.exe"` 指定路径。

## 在 Linux 主机上使用 AiCube-ISP 烧录和调试

1. 运行 AiCube-ISP，配置 `STC32G12K128`、内部 IRC **24.000 MHz**，打开 `build/servo_pwm.hex`。Linux 下可下载安装包并尝试用 Wine 运行。若 Wine 的 ISP 工具识别不到 HID Writer，在 Linux 主机的 Windows 虚拟机中运行 AiCube-ISP，并把 USB Writer 直通给虚拟机。[STC 下载工具](https://stcmicro.com/rjxz.html)
2. 首次烧录时，按住 SW1（P3.2），给扩展板重新上电。看到 **USB Writer (HID1)** 后松开 SW1，并在 AiCube-ISP 中开始下载。有 VBAT 供电时需同时断开它，才能用拔插 USB 实现冷启动。[STC32G 实验箱手册](https://stcmicro.com/pdf/stc32g12k128box-v9.6.pdf)
3. 固件运行后，Linux 会把 CDC 接口识别为 `/dev/ttyACM*`。用串口终端发送 `{"id":1,"cmd":"get"}` 并附加 LF，可以检查是否收到 JSON 回复。终端可选 115200 8N1，CDC 本身不依赖这个速率。
4. Keil 官方库支持通过 CDC 单独发送原始 8 字节 `@STCISP#`（不附加换行）切换到 USB HID ISP。[STC32G 技术手册，USB CDC 不停电 ISP](https://stcmicro.com/datasheet/stc32g-cn.pdf#page=130)

Linux 安装 PySerial 后可直接打开虚拟串口调试，按实际设备名替换 `/dev/ttyACM0`。

```bash
python3 -m serial.tools.miniterm --eol LF /dev/ttyACM0 115200
```

Linux 原生的 `stcgal -P stc8d` 可走 MCU 的串口 ISP，需单独接 P3.0（RXD）/P3.1（TXD）并共地。本板把这两脚用于 USB-C 的 D−/D+，H6 接的是应用 UART4。原生 UART ISP 需要另接测试线，并在使用 TTL 时断开 USB 数据线。[stcgal 使用说明](https://github.com/grigorig/stcgal/blob/master/doc/USAGE.md) · [STC32G 技术手册](https://stcmicro.com/datasheet/stc32g-cn.pdf)

## ESP32-S3 配置与 MCP

在 `idf.py menuconfig` 中选择 **Xiaozhi Assistant → ONE-G S3CAM 4G → UART1 device (4G / 舵机扩展板)**，保存后重新编译、烧录。

| 选项 | UART1 | 联网 |
| --- | --- | --- |
| ML307 4G modem (4G 模组) | ML307，默认选项 | 原有 4G / Wi-Fi 切换 |
| STC32G PWM servo board (舵机扩展板) | H6，115200 8N1 | Wi-Fi |

接扩展板前，断开 ML307 与 GPIO43/44 的信号连接，并使用 USB Serial/JTAG 作为 S3 主控制台。舵机模式下启动时短按 BOOT 可进入 Wi-Fi 配网。

| MCP 工具 | 参数 |
| --- | --- |
| `self.servo.get_angles` | 无参数，读取各路用途、目标角度、校准值和启用状态 |
| `self.servo.set_angle` | `channel`（1–4）、`angle_deg`、可选 `enabled`。默认启动时启用目标通道，停留后按**运动后状态**处理。 |
| `self.servo.set_after_motion` | `{"channel":4,"release":false}` 设置 CH4 运动后保持使能。默认 `release:true`，运动后停止 PWM。通道 0 可批量设置四路，保存后从下一次动作生效。 |
| `self.doll.move` | `target` 为 `all`、`hands`、`feet`、`left_hand`、`right_hand`、`left_foot`、`right_foot`、`neck`、`tail`、已配置的其他用途名称或 `center` |
| `self.servo.get` | 无参数，读取四路设定脉宽和使能位 |
| `self.servo.set` | 可传 `ch1_us` 至 `ch4_us` 和 `enable_mask`，只更新提供的字段 |

选择舵机模式后，在相同页面的 `Doll PWM servos (玩偶舵机)` 中配置每路用途、反向、角度限位和三点脉宽。默认 180° 舵机以中位为 0°，−90°／0°／+90° 对应 1000／1500／2000 µs。脉宽端点用于标定实际角度，角度限位用于约束动作范围。中位脉宽需要严格位于两端之间。若使用超出 1000–2000 µs 的校准值，需更新 STC 固件。

例如，调用 `self.servo.set_angle`，参数为 `{"channel":4,"angle_deg":25}`，可单独测试最左的 P23。调用 `self.doll.move` 并传 `{"target":"hands"}`、`{"target":"feet"}` 或 `{"target":"all"}` 可分别让双手、双脚或所有已分配用途的舵机按配置动作。各路默认幅度 30°、停留 400 ms、重复 3 次，可在调用中用 `amplitude_deg` 临时覆盖幅度。动作按通道限位缩小幅度。需要持续保持指定角度时，将该路设为 **保持使能** 再调用 `self.servo.set_angle`。以 `{"enable_mask":0}` 调用原始脉宽工具可停止四路脉冲，并取消待执行的动作。

## 舵机调试工具

使用 [PyQt5 舵机调试工具](tools/qt5_servo_debugger.py) 可通过 USB CDC 或 UART4 读取和控制四路舵机：

```bash
python3 -m pip install -r tools/requirements.txt
python3 tools/qt5_servo_debugger.py
```

上述命令在本工程目录执行。选择 CDC 的 `/dev/ttyACM*`，或者接到 UART4 的 USB-TTL 串口；串口参数固定为 115200 8N1、无流控。UART4 使用 H6：USB-TTL 的 TX 接 H6 RXD（3 脚）、RX 接 H6 TXD（4 脚），GND 接 H6 GND（5 脚）。选用与板级信号电平兼容的转换器，按板级设计为舵机供电；USB-TTL 不负责驱动舵机电源。避免 ESP32 和 USB-TTL 同时驱动 H6 RXD。

连接后自动读取当前状态。勾选或取消使能后，点击该路“应用本路”即可单独使能或关闭；使能时同时发送该路当前脉宽，不修改其他通道。也可以点击“应用四路设定”一起更新四路。**设备确认某路已使能后，拖动该路滑块或修改脉宽会自动发送并立即驱动舵机**；未使能的通道只修改待应用值。快速拖动会合并变化，每次等待上一条回复。设备状态栏显示回读值；“关闭全部输出”只发送 `enable_mask:0`，不改脉宽。“读取状态”会用设备返回值覆盖界面上未应用的修改。原始 JSON 可用于调试，工具自动分配并覆盖其中的 `id`；日志显示实际发送和接收的内容。超时或设备拒绝后需重新读取才能继续控制。

**注意：**使能或修改脉宽可能使舵机运动；确认行程、供电和机械安全后再应用。串口断开或关闭工具不会关闭 PWM；通信失败时应断开舵机电源，不要依赖界面按钮作为急停。

## UART4 / USB CDC JSON 协议

- UART4 使用 115200、8N1、无流控。两种接口都使用每行一条 ASCII JSON，行尾发送 LF（`0x0A`），也接受 CRLF。帧正文上限 192 字节。
- `id` 是 0–65535 的整数，回复回显请求 ID。主站收到回复后再发下一条。
- `cmd` 为 `get` 或 `set`。所有脉宽单位为 µs，固件允许 **500–2500** 用于舵机标定。使能掩码取值 0–15。
- `set` 至少提供一个设置字段。校验通过后一起更新，四路脉宽在 PWM 周期边界生效。校验失败时保留当前设定。
- 上电默认脉宽 1500 µs，四路关闭。运行中保留最后一次有效设定，串口断开后继续输出已使能的 PWM，复位后恢复上电默认值。读回的是设定值。

以下每一行分别发送。

```json
{"id":1,"cmd":"get"}
{"id":2,"cmd":"set","ch1_us":1500,"enable_mask":1}
{"id":3,"cmd":"set","ch1_us":1200,"ch2_us":1400,"ch3_us":1600,"ch4_us":1800,"enable_mask":15}
{"id":4,"cmd":"set","enable_mask":0}
```

第二条命令的成功回复示例。

```json
{"id":2,"ok":true,"ch1_us":1500,"ch2_us":1500,"ch3_us":1500,"ch4_us":1500,"enable_mask":1}
```

失败回复含 `error` 字段，可能为 `invalid_request`、`invalid_value`、`unknown_command` 或 `frame_too_long`。无法取出请求 ID 时为 `null`。
