# STC32G12K128 舵机扩展板 V1.0

舵机扩展板支持 Keil C251 和 Linux 原生 MCS‑251 构建。STC32G12K128 的 UART4 接收 ESP32-S3 UART1 发来的 JSON 命令，板上 USB-C 也提供 USB CDC 虚拟串口。两个入口共用同一套 JSON 命令和四路 50 Hz PWM 设定，回复从收到命令的接口发出。

P20～P23 可分别使用 50 Hz 定位舵机、360° 连续旋转舵机、WS2812 灯带、高阻数字输入或震动模块。默认都是定位舵机，PWM 关闭。详见[接口配置](../../docs/ONE-G/doc/扩展板接口配置.md)和[小车、手机遥控及蓝牙指令表](../../docs/ONE-G/doc/手机遥控与小车.md)。

**当前配套版本**　ESP32-S3 主控 V2.1.5，STC 固件 `20261229-vib1`。两块板分别升级，主控使用 `xiaozhi.bin`，STC 使用 `servo_pwm.hex`。主控可将 IO1 铜箔或 STC 数字输入映射到任意震动通道。STC 独立计时，40～3000 ms 后自动关断。

用 `info` 核对 `build` 为 `20261229-vib1`。配置通道后用 `ports_get` 核对 `vib_mask`，例如仅 CH1 设为震动时应为 `1`。`ports_set` 会重设四路用途并结束当前震动，写入时应一并提供其余通道的配置。

**历史版本 `20261229-rgb1`** 支持输入变化上报和闪烁灯，呼吸和闪烁的两段时间都能分别设置。`vib1` 保留这些功能。两版的 `info` 均返回 `io=1` 和 `max_effect=3`。安装配套 ESP32 主控应用后，可在热点和手机上选灯效、进入独立驾驶页。只用扩展板 USB 调试时无需主控。

**20261228-car2 修复了接口设置和灯光写入失效。** 使用原生构建的 `20261228-car1` 时，部分 16 位参数截为 8 位会取错字节。例如将 CH1 设为灯带时，`ports_set` 回复成功，实际 `rgb_mask` 仍为 0。请升级 STC。旧主控可继续用单色常亮。新版主控还可在配网页点 **检测扩展板** 读取 STC 版本和四路实际模式。

单接扩展板 USB 即可在[图形调试工具](tools/README.md)中检测、试灯和连续读取电平。Linux 下执行 `python3 stc.py status` 也可只读检查应用版本。连接多块 STC 时用 `python3 stc.py status --port /dev/ttyACM0` 指定实际端口。查询版本不进入 ISP。

## 接线

| 扩展板 H6 | STC32G12K128 | ESP32-S3 V2.1 |
| --- | --- | --- |
| 3 RXD | P0.2 / RXD4 | GPIO43 / UART1 TX |
| 4 TXD | P0.3 / TXD4，经板上分压 | GPIO44 / UART1 RX |
| 5 GND | GND | GND |
| 1、2 VBAT | 扩展板电源输入 | 按板级供电设计接线 |
| 6 NC | 空脚 | 悬空 |

USB-C 朝下时，顶部四个 PWM 接头按下表从左到右排列。[舵机板布局图](<../DOC/截图 2026-11-24 22-37-20.png>)

| 板上顺序 | 丝印 | JSON 通道 | 使能位 | 接头 | ESP32 默认用途 |
| --- | --- | --- | --- | --- | --- |
| 最左 | P23 | `ch4_us` | bit 3 | H4 | 左手 |
| 左二 | P22 | `ch3_us` | bit 2 | H3 | 右手 |
| 右二 | P21 | `ch2_us` | bit 1 | H1 | 左脚 |
| 最右 | P20 | `ch1_us` | bit 0 | H2 | 右脚 |

图中每组从左到右为 PWM 信号、+5 V、GND，对应接头 3、2、1 脚。禁止输出后 PWM 信号为低，舵机接头仍由 5 V 电源供电。固件运行时 RUN_LED1 常亮。UART4 或 USB CDC 收到有效的 `set` 指令时，RUN_LED1 闪烁，指令结束后恢复常亮。`get` 查询保持当前灯态。

灯带的 DIN 接选定接头 3 脚。使用外部 5 V 给 60 颗灯珠供电，与接头 1 脚共地，接头 2 脚留空。开关跨接 3 脚与 1 脚，R5～R8 将信号上拉到 5 V。左侧 CN2 的 DATA 不参与四路模式切换。

## STC 编译与烧录

复制舵机子工程时保留整个目录结构。Keil 工程及已打开文件以 `servo_pwm.uvproj`
所在目录为基准。复制后从新目录打开工程，重新编译生成 MAP、LST 和固件。

1. 用包含 STC 器件支持的 Keil µVision / C251 打开 `servo_pwm.uvproj`，执行 Build，生成 `build/servo_pwm.hex`。
2. 用 STC-ISP 选择 `STC32G12K128`，内部 IRC 设为 **24.000 MHz**，加载该 HEX。使用 USB ISP 时，按住板上 SW1（P3.2）并给扩展板重新上电，等 STC-ISP 识别到 USB Writer 后松开 SW1，再开始下载。
3. 烧录后通过 USB CDC 或 H6 发送下方 `get` 报文。复位后应读到四路 1500 µs、`enable_mask:0`。

## Linux 和 Windows 单文件升级器

下载[扩展板升级器](https://ruiofang.github.io/oneg-ai-toy-guide/#stc-upgrade)，或打开刷机包的 `STC/` 目录。程序内置 Python、Tcl/Tk、串口和 HID 库以及 `servo_pwm.hex`。只升级 STC32G12K128 扩展板，ESP32-S3 另用主控固件升级入口。

- Linux x86_64 桌面版（在 Ubuntu 22.04 构建和测试）解压后双击 `ONE-G-STC-Upgrade`，或在所在目录运行 `./ONE-G-STC-Upgrade`。若解压后没有执行权限，先运行 `chmod +x ONE-G-STC-Upgrade`。无需激活 Conda 或安装 Python 包。
- Windows 10/11 x64 双击 `ONE-G-STC-Upgrade.exe`。

**正常通过 USB CDC 直接下载，全程无需按 SW1。**

![STC 扩展板只接底部 USB-C 数据线，顶部四路和右侧 H6 留空](../DOC/STC-USB-CDC.jpg)

1. 两板断电，断开 H6、舵机、车轮、灯带和按键。关闭占用串口的软件。按图用 USB 数据线只连接一块扩展板。
2. 点 **刷新设备**，选择扩展板的 `/dev/ttyACM*` 或 COM 串口。可点 **读取设备** 核对运行版本。若已是 `20261229-vib1` 即可跳过升级。显示 `unknown_command` 表示当前程序不支持 `info` 查版本，仍可先尝试 CDC 下载。内置固件版本只表示写入目标。
3. 选用内置固件，点 **开始升级** 并确认。工具通过 CDC 发送 `@STCISP#`，在同一个物理 USB 位置跟踪自动切换后的 Writer。擦写开始后不要拔线。
4. 工具检查芯片 ID、IRC、每个写入块的应答和完成应答。复位后等待同一 USB 位置的 CDC 应用回复 `info`。只有应用名和预期版本匹配才显示 **升级成功**。如果显示 **写入完成，应用未确认**，等操作结束后重新上电，点 **刷新设备 → 读取设备** 检查应用标识。确认版本不等同于逐字节读回 Flash。

<details>
<summary>没有 CDC 串口或自动切换失败时手动进入 USB Writer</summary>

先检查数据线、串口占用和权限。确认工具已停止、没有正在写入，再断开 USB。按住图中 USB-C 右侧标有 `P32` 的按键（SW1）插入 USB，识别到 USB Writer 后松开。点 **刷新设备**，选择对应 Writer，点 **开始升级** 并确认。

</details>

**选择文件** 可选用兼容的 Intel HEX，工具校验记录、地址范围和复位入口。外部 HEX 没有 ONE-G 应用标识时不能自动确认运行版本。点 **恢复内置** 返回随包固件。若 Windows 因缺少 USB 位置而拒绝自动切换，请使用上面的 SW1 方法。

### Linux 命令行

下列命令分别进行离线自检、列举设备、只读查询运行版本。请将示例串口改为实际设备。自检显示的是内置 HEX 的版本，列举设备不会打开串口。

```bash
./ONE-G-STC-Upgrade --check
./ONE-G-STC-Upgrade --list
./ONE-G-STC-Upgrade status --port /dev/ttyACM0
```

确认要擦写目标板后，运行 `./ONE-G-STC-Upgrade flash-cdc --port /dev/ttyACM0`。手动进入 USB Writer 时改用 `./ONE-G-STC-Upgrade flash`。两者默认使用内置 HEX，可在末尾指定其他 HEX。命令行写入不会再次询问。使用 `probe --port` 会进入 ISP，只查版本请用 `status`。

### 重建 Linux 升级器和调试器

在 Ubuntu 22.04 x86_64 和本工程目录执行以下命令。已有目标固件时可跳过原生编译，最后一步加 `--firmware /path/to/servo_pwm.hex`。输出为 `build/linux/ONE-G-STC-Upgrade`，构建脚本会比对内置 HEX 并在隔离的环境变量下运行离线自检。

```bash
./build-native.sh
sudo apt install python3-venv python3-tk python3-hid python3-serial libpython3.10 binutils
/usr/bin/python3 -m venv --system-site-packages build/venv-upgrade
build/venv-upgrade/bin/python -m pip install pyinstaller==6.15.0
build/venv-upgrade/bin/python build_linux.py
```

要打包独立的 USB 调试器，给同一环境安装 `tools/requirements.txt`，运行 `build/venv-upgrade/bin/python build_linux.py --debugger`。输出 `build/linux/ONE-G-STC-Debug`。用 `./ONE-G-STC-Debug --check` 离线检查 Qt 界面、串口库和灯效控件。调试器不包含固件，也不执行下载。

### 重建 Windows 升级器和调试器

在 Linux 工作站重建 EXE 需要 Python 3.10+、Go 和本项目批量烧录工具的 Windows x64 运行包。`build_windows.py` 从运行包取 Python 3.13、Tk 与 PySerial，使用固定 SHA-256 的 [hidapi 0.16.0 Windows x64 wheel](https://pypi.org/project/hidapi/0.16.0/#files)，不包含 ESP32 镜像。默认输出为 `build/windows/ONE-G-STC-Upgrade.exe`。

构建脚本依次在工作区的 `DIY_TOOL` 和 `DIY_TOOL/历史备份` 查找 `ONE-G-USB-Batch-windows-x64.zip`。放在其他目录时可用 `--runtime` 指定完整文件路径。

```bash
./build-native.sh
python3 -m pip download --no-deps --only-binary=:all: --platform win_amd64 --python-version 313 --abi cp313 --implementation cp hidapi==0.16.0 -d build
python3 build_windows.py
```

如需另行生成单文件调试器 `build/windows/ONE-G-STC-Debug.exe`，使用同一运行包并准备 Windows x64 的 Qt 依赖。构建脚本会验证各 wheel 的 SHA-256。以下命令在本工程目录执行。

```bash
python3 -m pip download --only-binary=:all: --platform win_amd64 --python-version 313 --abi cp313 --implementation cp PyQt5==5.15.11 PyQt5-Qt5==5.15.2 PyQt5-sip==12.17.2 -d build/qt-wheels
python3 build_windows.py --debugger
```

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

普通升级优先用 `./flash-cdc.sh`，无需按键。默认使用 `/dev/ttyACM0` 和 `build/native/servo_pwm.hex`。需要指定其他串口或固件时，用 `./flash-cdc.sh --port /dev/ttyACM1 /path/to/firmware.hex`。请确认目标，以下命令会写入固件。

```bash
sudo apt install python3-hid python3-serial
./flash-cdc.sh
```

工具会通过 CDC 发送进入 ISP 的命令，只跟踪同一 USB 端口重新出现的 HID Writer，再写入 HEX。`./probe-native.sh --port /dev/ttyACM0` 可验证 CDC 切换并识别芯片。若需要仅切换模式，可以用 `./boot-isp.sh /dev/ttyACM0`。一次操作只能指定 `--port` 或 `--path` 其中之一。Linux 原生固件已在 ISP 7.4.2U、IRC 24 MHz 的 STC32G12K128 上验证 CDC 切换。旧固件若切换超时，先用 SW1 进入 HID 并写入新版固件一次。[STC32G 技术手册，USB 不停电下载](https://stcmicro.com/datasheet/stc32g-cn.pdf#page=130)

仅在没有 CDC 或自动切换失败时用 `./flash-native.sh` 等待 USB Writer。按住 SW1 给扩展板重新上电，识别后松开，工具发现 Writer 即开始烧录。默认等待 60 秒，可用 `--wait-timeout 120` 延长，`--wait-timeout 0` 立即检查，或按 Ctrl+C 退出。

批量烧录时加 `--loop`。每轮写入完成后，换上下一块板，按住 SW1 重新上电即可。同一个 USB Writer 连接只尝试一次，写入失败时拔下该板即可继续。默认持续等待换板，按 Ctrl+C 结束并查看完成和失败次数。需要限制每轮等待时可加 `--wait-timeout 120`。

```bash
./flash-native.sh --loop
./flash-native.sh --loop /path/to/firmware.hex
```

`probe-native.sh` 识别芯片和当前 IRC。`flash-native.sh` 默认烧录 `build/native/servo_pwm.hex`，也可传入其他 HEX 路径。工具在擦除程序区前检查 HEX 校验、代码地址和芯片型号，并校验每个 64 字节写入块及写入结束应答。ISP 7.4.xU 的 IRC 未设定或偏离 24 MHz 时，工具读取芯片的 24 MHz 出厂校准值，在烧录时自动写入并检查应答。若读不到受支持的校准值，工具会在擦除前退出，可用 AiCube-ISP 设定 24 MHz。写入完成后，可通过 CDC 发送 `{"id":1,"cmd":"get"}` 确认应用已启动。[STC 实验箱手册，USB ISP 预置频率](https://stcmicro.com/pdf/stc32g12k128box-v9.4.pdf#page=5)

ISP 7.4.2U 实板已验证从 IRC 未设定烧录并复位后回读 `24.000 MHz`，应用重新枚举为 CDC 并响应 `get`。ISP 7.4.6U 实板已验证在 IRC 预先设为 24 MHz 时的固件写入和 CDC 枚举。

这些脚本默认使用 `/usr/bin/python3`，可读取 Ubuntu 系统安装的 Python 包，也可通过 `STC_PYTHON` 指定虚拟环境的 Python。用 `--help` 查看各脚本接收的参数。

直接使用 `stc.py` 时，Ubuntu 的 `python3-hid` 和 `python3-serial` 是 apt 包名。Conda 或 venv 中请使用当前解释器运行 `python3 -m pip install -r requirements-stc.txt`，对应的 pip 包为 `hidapi` 和 `pyserial`。旧下载包缺少该清单时可执行 `python3 -m pip install hidapi pyserial`。用 `python3 -c "import hid, serial; print(hid.device, serial.VERSION)"` 检查当前环境。上述依赖只用于源码版。

系统能看到 STC USB Writer（`34bf:1001`）但当前桌面用户缺少读写权限时，探测和烧录脚本会请求一次系统管理员授权，安装 `70-stc-usb-writer.rules`，刷新当前下载器并自动重试。规则同时支持 libusb 和 hidraw。授权后工具仍以普通用户运行，后续插入同类下载器可直接使用。连接多个 Writer 时，用 `./probe-native.sh --path PATH` 和 `./flash-native.sh --path PATH` 指定枚举到的 HID 路径。

单次 `flash`、`flash-cdc` 写入带版本标识的 HEX 后，工具等待同一 USB 位置的 CDC 重新上线，并核对运行的应用名称和版本。若停在“写入完成，应用未确认”，先松开 SW1，重新上电，再用 `python3 stc.py status` 检查。循环烧录只统计写入完成次数。没有版本标识的 HEX 需要自行核对应用。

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

已烧录的设备可直接在配网页面 **硬件设置 → UART1 扩展模块** 选择舵机扩展板并重启。编译默认值可在 `idf.py menuconfig` 中选择 **Xiaozhi Assistant → ONE-G S3CAM 4G → UART1 device (4G / 舵机扩展板)**，保存后重新编译、烧录。

| 选项 | UART1 | 联网 |
| --- | --- | --- |
| ML307 4G modem (4G 模组) | ML307，默认选项 | 原有 4G / Wi-Fi 切换 |
| STC32G PWM servo board (舵机扩展板) | H6，115200 8N1 | Wi-Fi |

接扩展板前，断开 ML307 与 GPIO43/44 的信号连接，并使用 USB Serial/JTAG 作为 S3 主控制台。舵机模式下启动时短按 BOOT 可进入 Wi-Fi 配网。

| MCP 工具 | 参数 |
| --- | --- |
| `self.servo.get_angles` | 无参数，读取各路模式，以及舵机用途、目标角度、校准值和启用状态 |
| `self.rgb.set` | `channel` 为 1～4，`r`、`g`、`b` 各 0～255，默认各 255，`brightness` 为 0～100，默认 30。默认流动彩虹，指定颜色而省略灯效时常亮。呼吸灯与闪烁灯可同时传 `on_ms` 和 `off_ms`，否则沿用网页时长。灯珠数按网页设置。 |
| `self.rgb.get` / `self.io.get` | 指定 `channel`，读取该路灯光设定或输入电平 |
| `self.servo.set_angle` | `channel`（1–4）、`angle_deg`、可选 `enabled`。默认启动时启用目标通道，停留后按**运动后状态**处理。 |
| `self.servo.set_after_motion` | `{"channel":4,"release":false}` 设置 CH4 运动后保持使能。默认 `release:true`，运动后停止 PWM。通道 0 可批量设置四路，保存后从下一次动作生效。 |
| `self.doll.move` | `target` 为 `all`、`hands`、`feet`、`left_hand`、`right_hand`、`left_foot`、`right_foot`、`neck`、`tail`、已配置的其他用途名称或 `center` |
| `self.servo.get` | 无参数，读取四路设定脉宽和使能位 |
| `self.servo.set` | 可传 `ch1_us` 至 `ch4_us` 和 `enable_mask`，只更新提供的字段 |

选择舵机模式后，在相同页面的 `Doll PWM servos (玩偶舵机)` 中配置每路用途、反向、角度限位和三点脉宽。默认 180° 舵机以中位为 0°，−90°／0°／+90° 对应 1000／1500／2000 µs。脉宽端点用于标定实际角度，角度限位用于约束动作范围。中位脉宽需要严格位于两端之间。若使用超出 1000–2000 µs 的校准值，需更新 STC 固件。

例如，调用 `self.servo.set_angle`，参数为 `{"channel":4,"angle_deg":25}`，可单独测试最左的 P23。调用 `self.doll.move` 并传 `{"target":"hands"}`、`{"target":"feet"}` 或 `{"target":"all"}` 可分别让双手、双脚或所有已分配用途的舵机按配置动作。各路默认幅度 30°、停留 400 ms、重复 3 次，可在调用中用 `amplitude_deg` 临时覆盖幅度。动作按通道限位缩小幅度。需要持续保持指定角度时，将该路设为 **保持使能** 再调用 `self.servo.set_angle`。以 `{"enable_mask":0}` 调用原始脉宽工具可停止四路脉冲，并取消待执行的动作。

## 舵机调试工具

Windows 10/11 x64 直接运行 `ONE-G-STC-Debug.exe`。源码版使用 [PyQt5 调试器](tools/qt5_servo_debugger.py)，详见[操作说明和接线](tools/README.md)。

```bash
python3 -m pip install -r tools/requirements.txt
python3 tools/qt5_servo_debugger.py
```

连接时只读取版本、各路模式、输入和脉宽。**接口与 IO 测试** 支持临时分配用途和连续监测开关。**WS2812 灯光** 可逐路设灯效、颜色、灯珠数、最高亮度和两段时长，试灯和关灯后自动回读确认。临时模式不会写入主控。重新上电后，主控会下发已保存的设置。

**定位舵机** 只操作当前的定位通道。已使能时，拖动滑块会驱动舵机。**关闭全部定位 PWM** 仅停止定位脉冲。断开串口或退出软件不会自动关灯或停止 PWM。更换外设前请先停止输出并断电。

## UART4 / USB CDC JSON 协议

- UART4 使用 115200、8N1、无流控。两种接口都使用每行一条 ASCII JSON，行尾发送 LF（`0x0A`），也接受 CRLF。请求正文上限 192 字节。带两段时长的最长灯光回复含 LF 为 127 字节，接收行缓冲区至少 128 字节。
- `id` 是 0–65535 的整数，回复回显请求 ID。主站收到回复后再发下一条。
- 舵机命令 `cmd` 为 `get` 或 `set`。所有脉宽单位为 µs，固件允许 **500–2500** 用于舵机标定。使能掩码取值 0–15。
- `set` 至少提供一个设置字段。校验通过后一起更新，四路脉宽在 PWM 周期边界生效。校验失败时保留当前设定。
- 上电默认脉宽 1500 µs，四路关闭。串口断开后定位舵机继续输出已使能的 PWM，连续旋转舵机有独立限时。复位后恢复上电默认值。读回的是设定值。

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

失败回复含 `error` 字段，可能为 `invalid_request`、`invalid_value`、`unknown_command`、`wrong_mode` 或 `frame_too_long`。无法取出请求 ID 时为 `null`。

### 输入变化上报

从 io1 开始，STC 在每次成功的 `ports_set` 后重新采集初值，输入模式下约每 20 ms 采样，初值稳定后各路独立比较，连续两次一致才更新。UART4 主动发送完整快照，USB CDC 空闲时也发送。主站应按行区分事件与请求回复，收到以下无 ID 事件后继续等待对应 ID。USB 忙时可能漏报，需用 `ports_get` 读当前值。

```json
{"event":"io","input_mask":6,"levels":2,"changed":0}
{"event":"io","input_mask":6,"levels":6,"changed":4}
```

CH1 至 CH4 对应 bit 0 至 bit 3。第一行 CH2 高、CH3 低，`changed=0` 表示初值。第二行 CH3 变为高。高低有效、一次触摸、舵机动作和表情均由主控判定。

### 接口模式、灯光、震动和输入

| 命令 | 请求字段 | 成功回复（另含 id 和 ok） |
| --- | --- | --- |
| `info` | 无 | `app` 为 `ONE-G-STC32G12K128`，`build` 为应用构建标识，`max_effect` 为支持的最大灯效编号，旧版本缺省时按 0 处理 |
| `ports_set` | 必传 `rgb_mask` 和 `input_mask`，可传 `spin_mask`、`vib_mask`（省略为 0）。四者均为 0～15，不能重叠。每个连续旋转通道必须提供相应 `chN_us` 停转脉宽。其余通道是定位舵机。 | 四个模式掩码和 `enable_mask` |
| `ports_get` | 无 | 四个模式掩码、`enable_mask` 和输入电平位图 `levels`，只保留输入通道的位 |
| `vibrate` | `channel` 为 1～4，`ms` 为 40～3000，步长 20，填 0 立即停止 | `channel`、`ms` |
| `drive` | `ms` 为 100～3000，至少一个连续旋转通道的 `chN_us`，与本通道停转点相差不超过 500 µs | 四路脉宽、`enable_mask`、`drive_mask` |
| `stop` | 无 | 同 `drive`，`drive_mask` 为 0 |
| `rgb_set` | `channel` 为 1～4，另传至少一项 `r`、`g`、`b`（各 0～255）、`brightness`（0～100%）、`count`（1～60 颗）、`effect`（0～3）或一对 `on_ms`、`off_ms` | `channel`、`r`、`g`、`b`、`brightness`、`count`、`effect`。使用分段时间时另含 `on_ms`、`off_ms` |
| `rgb_get` | `channel` 为 1～4 | 与 `rgb_set` 相同 |

位图 bit 0～3 分别对应 CH1～CH4。更改模式会解除该路原有的 PWM 使能，切回定位舵机不会自动启动。对非定位通道发送 `set` 脉宽或使能、向非灯带通道发送灯光命令会整帧拒绝，返回 `wrong_mode`。`set` 的 `enable_mask:0` 只关闭定位 PWM，连续旋转用 `stop`，关灯用 `rgb_set` 的 `brightness:0`。换线前停车、关灯并断电。

震动仅使用高电平有效、IN 兼容 5 V 的驱动模块。按模块额定规格独立供电并共地，禁止直连裸马达。信号线有上拉，上电或复位时可能短震。下面示例将 CH1 设为震动、CH2 为输入，随后试震、停震。每次 `ports_set` 均重设全部通道并取消之前的震动。STC 按 20 ms 中断计时，起始相位可带来一个周期内的误差。有效的再次触发会重新计时。

```jsonl
{"id":6,"cmd":"ports_set","rgb_mask":0,"input_mask":2,"vib_mask":1}
{"id":7,"cmd":"vibrate","channel":1,"ms":200}
{"id":8,"cmd":"vibrate","channel":1,"ms":0}
```

下面依次将 CH1 设为灯带、CH2 设为开关输入、CH3 和 CH4 保留舵机，再依次设置红色常亮、流动彩虹、红色呼吸、红色闪烁，最后查询和关灯。可通过调试工具的 **接口与 IO 测试** 和 **WS2812 灯光** 页面完成相同操作。手动调试可在 USB CDC 或 UART4 逐条发送，工具的原始 JSON 框会自动填写 ID。

```json
{"id":10,"cmd":"ports_set","rgb_mask":1,"input_mask":2}
{"id":11,"cmd":"rgb_set","channel":1,"count":60,"r":255,"g":0,"b":0,"brightness":10}
{"id":12,"cmd":"rgb_set","channel":1,"effect":1}
{"id":13,"cmd":"rgb_set","channel":1,"effect":2,"on_ms":650,"off_ms":1350}
{"id":14,"cmd":"rgb_set","channel":1,"effect":3,"on_ms":200,"off_ms":800}
{"id":15,"cmd":"rgb_get","channel":1}
{"id":16,"cmd":"ports_get"}
{"id":17,"cmd":"rgb_set","channel":1,"brightness":0}
```

| `effect` | 效果 | 选色与亮度 |
| --- | --- | --- |
| 0 | 单色常亮 | 全串使用指定 RGB，按亮度缩放 |
| 1 | 流动彩虹 | 同一时刻沿全串分布一圈色相，向灯带末端流动。单颗时循环变色。保留选色但不参与配色 |
| 2 | 呼吸灯 | `on_ms` 渐亮，`off_ms` 渐暗，使用选定颜色和最高亮度 |
| 3 | 闪烁灯 | `on_ms` 亮灯，`off_ms` 灭灯，整串同步 |

从其他模式切入灯带时，预设为 60 颗、流动彩虹、30%。`ports_set` 先清屏，等到 `rgb_set` 才开始播放，避免主控下发已保存的关灯状态前闪亮。只用 USB 时点调试器的「试灯」，或发送 `{"id":18,"cmd":"rgb_set","channel":1,"brightness":30}` 启动刚切入的预设。

**分段时间**用整数毫秒，`on_ms`、`off_ms` 必须同时传入，单段 100～30000，两段总和至少 500。只用于灯效 2、3。仅改时间可省略 `effect`，当前必须为呼吸或闪烁。每次明确指定 `effect` 却不带时间时，2 兼容旧 96 帧呼吸（约 3.84 秒，回复省略两段时间），3 使用 500 ms 亮、500 ms 灭。ESP32 热点配置独立保存呼吸 `rise_ms/fall_ms` 和闪烁 `on_ms/off_ms`，向 STC 只下发当前使用的一对。新设呼吸默认渐亮、渐暗各 1000 ms。

亮度 0 关灯并停止周期刷新。只发亮度或数量时保持原灯效和分段时长。若发送任一颜色分量但未带 `effect`，自动切回常亮，兼容旧客户端。需要更换呼吸灯颜色时同时传 `"effect":2`。`rgb_get` 返回选定的颜色、最高亮度和灯效，无法测量实际发光。缩短灯串时第一帧尾部补黑，避免残亮。

动态效果由 STC 使用 PWM 的 50 Hz 节拍自行刷新。彩虹和呼吸目标 25 帧/秒，彩虹 96 帧一轮约 3.84 秒。闪烁每 20 ms 判断一次，仅在亮灭切换或重试时发帧。分段计时保留跨周期的毫秒余数，实际跳变受刷新节拍和通信负载影响。四路共用一个 180 字节 GRB 缓冲区，轮流输出。UART4 收到数据时可中断当前帧，处理完再重发，繁忙时跳过过期帧。主控只下发参数，无需持续发送灯带数据。

CH2 开关断开时 `levels` 为 2，接地时为 0。STC 独立复位后恢复四路舵机且关闭 PWM。ESP32 在启动时下发保存在 NVS 的模式及开机灯光，读取或控制扩展接口时发现模式不一致会重新下发模式。USB CDC 的临时配置不会写入 ESP32。

### 限时行驶

以下示例将 CH1、CH2 设为停转点 1500 µs 的连续旋转舵机，CH3 设为灯带，CH4 设为开关。假定左右轮安装方向相反，满速偏移 300 µs，以 25% 速度运行约 400 ms。逐条发送，每次等待回复。仅在架空车轮时试转。

```json
{"id":20,"cmd":"info"}
{"id":21,"cmd":"ports_set","rgb_mask":4,"input_mask":8,"spin_mask":3,"ch1_us":1500,"ch2_us":1500}
{"id":22,"cmd":"drive","ms":400,"ch1_us":1575,"ch2_us":1425}
{"id":23,"cmd":"stop"}
{"id":24,"cmd":"get"}
```

停转点必须在 1300～1700 µs 内。`ports_set` 是完整模式配置，每次执行都解除行驶。`drive` 以本次指定的通道替换上次行驶组，退出组的通道先发停转脉冲。`ms` 向上取整到 20 ms 的整数倍。由 STC 的 PWMB 中断独立倒计时，超时或收到 `stop` 时发 6 个周期的停转脉冲然后关闭输出。灯光、输入查询和定位舵机命令不会续期。`drive_mask` 只表示还在执行限时指令的通道，停转阶段位已清零。未配置连续旋转时，原有 `get` 和 `set` 回复格式不变。复位后须重新下发模式。

### 验证

在本目录执行 `python3 -m unittest discover -s tests -v`。测试覆盖四路各 5 种用途的全部 625 种组合、震动定时和停震、越界参数、行驶超时、停转和复位。先编译 HEX 可同时验证 Windows 两种 HID 报告长度的完整模拟写入。测试还会逐颗核对所有 1～60 颗长度的 96 帧彩虹、呼吸曲线、不等长亮灭、计时回绕、最大回复、四路轮询、串口中断重发和灯效运行中的行驶超时。使用本地 SDCC 时会检查四路输出的汇编序列，已有原生 HEX 时还会校验链接后的循环跳转。WS2812 采用 GRB 高位在前，24 MHz、WTST=0 下按每位 30 个时钟设计，0/1 高电平目标分别为 8/16 个时钟，帧间低电平超过 280 µs。参考 [STC32G 技术手册附录 A](https://stcmicro.com/datasheet/stc32g-cn.pdf) 和 [WS2812B-V5 时序](https://www.world-semi.com/web/userfiles/productfile/WS2812B_V5WDatasheet_V6.1_EN.pdf#page=3)。

实板验收时，用逻辑分析仪测量首颗 DIN 及另一通道的 50 Hz PWM。分别测试纯红、绿、蓝，60 颗流动彩虹、650/1350 ms 呼吸、200/800 ms 闪烁、缩短长度、关灯及开关两种电平。更换编译器或改用 Keil 时重新核对波形。
