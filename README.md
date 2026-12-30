# ONE-G-ESP32S3-CAM-4G-V2.1

**主控固件 V2.1.5** · 2026-12-30 · [更新记录与升级选择](docs/ONE-G/doc/更新记录.md) · [板级使用说明](main/boards/one-g-s3cam-4g-v2.1/README.md)

> **ESP-IDF 版本要求：≥ v5.4.0**（推荐 v5.5.x，本项目使用 v5.5.2 开发测试）

## 简介

ONE-G-ESP32S3-CAM-4G-V2.1 小智 AI 聊天机器人控制板套件，支持 Wi-Fi 和 4G 两种联网模式。

## V2.1.5 更新要点

| 需要的功能 | 本次变化 | 如何升级 |
| --- | --- | --- |
| 玩偶舵机保存 | 缩小四路配置记录，降低存储空间分散时的写入失败率。失败时页面显示具体原因和错误码 | 已装 V2.1.5 的设备可手动更新主控应用，见[同版本保存修复](docs/ONE-G/doc/更新记录.md#玩偶舵机保存修复) |
| 自定义语音唤醒 | 修复启动和双麦对话初始化时的 WakeNet 误告警。沿用 MultiNet5 和当前唤醒词 | 已使用配套分区和 MultiNet5 资源的设备，只需更新主控应用 |
| IO1 铜箔触摸 | 在 **玩偶舵机 → 主控 IO1** 选择触摸，可联动待机唤醒、表情或定位舵机 | 默认保留音量加键。启用前先看[硬件要求与校准](docs/ONE-G/doc/扩展板接口配置.md#接线前先核对硬件) |
| 定时震动 | 可由触摸、数字输入或[手机遥控](docs/ONE-G/doc/手机遥控与小车.md)触发，默认 200 ms | 主控升级至 V2.1.5，扩展板另刷 STC `20261229-vib1` |

配网热点的 **固件升级 → 上传并校验** 接收主控应用 `build/xiaozhi.bin`。校验通过后点 **重启应用更新**，重连热点核对运行版本和应用标识。STC 使用独立的 [HEX 升级流程](SERVO_STC32G12K128/SERVO_PWM_STC32G12K128/README.md#stc-编译与烧录)。

## 硬件配置

| 项目 | 规格 |
|------|------|
| 主控 | ESP32-S3R8 |
| 存储 | 16MB NOR Flash |
| 音频编解码 | ES8311（DAC）+ ES7210（ADC），支持硬件 AEC |
| 麦克风 | 双全指向 MEMS 麦克风 ZTS6216 |
| 电源管理 | AXP173，固件充电档位 4.2 V / 780 mA，长按 4 秒关机 |
| 显示屏 | GC9D01、GC9A01 或 ST7789，分辨率见[屏幕设置](main/boards/one-g-s3cam-4g-v2.1/README.md#网页硬件设置v21) |
| 摄像头 | 可选 DVP 模组，支持 GC0308、GC2145、OV2640、OV3660、OV5640 |
| 扬声器 | 4Ω 5W，AXP173 EXTEN 控制功放 |
| 电池 | 3.7V 锂电池 |
| 网络 | WiFi + ML307 4G（双网络可切换） |
| 按键 | 电源及唤醒键（AXP173 PEK）、音量减键（BOOT）、音量加键（GPIO1，可配置为触摸） |
| LED | RGB 指示灯 + 充电指示灯 |

## 功能特性

- **语音唤醒** 默认使用「你好万机」（`ni hao wan ji`），可在配网热点[修改唤醒词](main/boards/one-g-s3cam-4g-v2.1/README.md#网页修改自定义唤醒词)。
- **设备端 AEC**：ES8311 + ES7210 硬件回声消除电路 + AFE 软件算法优化
  - 对话时 AEC 滤波器长度为 8。混音使用 VC，双麦阵列使用 SR，详见[麦克风与 BSS 配置](docs/ONE-G/doc/麦克风与BSS配置说明.md)。
  - AGC 自动增益控制，抑制残留回声
  - 播放期间默认将 AEC 处理后的上行音量降至 20%，可调整语音打断灵敏度。
- **双网络模式**：启动时按 BOOT 键切换 WiFi / 4G
- **节能管理**：电池供电时自动休眠/关机，充电时阻止休眠
- **电源管理**：长按关机自动关闭所有电源输出（含摄像头 LDO2 ，语音芯片LDO3/LDO4），关机后仍可充电
- **MCP 工具**：支持 MCP 协议扩展工具
- **舵机扩展板**的 P20～P23 可独立选择定位舵机（默认）、360° 连续旋转舵机、WS2812 灯带、IO 输入或震动模块。灯带每路 1～60 颗，支持常亮、流动彩虹、呼吸和闪烁。见[接口配置](docs/ONE-G/doc/扩展板接口配置.md)、[Linux 和 Windows 扩展板升级](SERVO_STC32G12K128/SERVO_PWM_STC32G12K128/README.md#linux-和-windows-单文件升级器)和 [USB 调试](SERVO_STC32G12K128/SERVO_PWM_STC32G12K128/tools/README.md)。
- **手机遥控**支持两轮或四轮差速小车、玩偶、灯带、震动模块与开关。保存小车设置后可从热点单独打开驾驶页，手机遥控验证后直接进入驾驶页。正常联网后，局域网网页（默认）和 BLE 串口二选一。先在配网热点设置六位控制码。见[小车配置、语音示例和 BLE 指令表](docs/ONE-G/doc/手机遥控与小车.md)。
- **OTA 更新**：ONE-G 固件从 ONE-G 静态 OTA 服务更新，语音服务配置仍从小智官方 OTA 服务获取

## 按键说明

| 按键 | 短按 | 长按 | 双击 |
|------|------|------|------|
| 电源键（PEK） | 开机或唤醒、打断对话 | 4s 关机 | — |
| BOOT 键 | 运行时音量减 10，启动时按模块配置进入配网或切换网络 | 默认按住 5 秒松手进入配网，达到 10 秒松手恢复出厂 | 空闲时切换 AEC 开关 |
| 音量+键（IO1 默认模式） | 音量+10 | 静音 | — |

## 使用说明

配网时连接设备显示的 `xiaozhi-xxxx` 热点，再打开 `http://192.168.4.1`。配网和遥控分开。即使已选蓝牙或忘记控制码，也可用 BOOT 进入原配网页面重设。配网时两种遥控服务都不启动。

主控正常连上 Wi-Fi 后，屏幕上方显示局域网 IP 约 15 秒，重连后会再次显示。已选择 **局域网网页** 并设置六位控制码时，手机接入同一局域网，在浏览器输入 `http://屏幕上的IP/`。错过提示可问小智“手机遥控地址是什么”。

- 2026/3/18 后已升级为兼容摄像头版本，IO变更固件不再与立创开源版固件通用

## OTA 地址与语音服务

固件 OTA 和语音服务使用两个地址：

| 用途 | 配置 | V2.1 默认值 |
|------|------|------|
| 固件升级 | `CONFIG_ONE_G_OTA_URL` | `http://120.27.145.121:8090/xiaozhi/AI_Board_V2.1/CAA/OTA/` |
| 语音服务配置 | `CONFIG_OTA_URL` | `https://api.tenclass.net/xiaozhi/ota/` |

可以在 `idf.py menuconfig` 的 `Xiaozhi Assistant → ONE-G S3CAM 4G`
中修改 `ONE-G firmware OTA URL`。如果设备曾经在配网页面保存过 `wifi.ota_url`，
该值优先于 `sdkconfig` 中的编译期地址。V2.1 配网页面的 **固件升级** 标签页直接显示可编辑的固件 OTA 地址。留空并保存即可使用编译默认地址。恢复出厂设置会恢复默认地址和自动更新。

静态服务器提供 `latest.json` 和清单指向的固件 BIN。在网页填写静态目录或完整的
`latest.json` 地址，设备会用 `GET` 获取清单。探测自定义目录时若找不到有效清单，
设备再按原地址尝试动态 OTA。V2.1 默认自动更新，也可在配网页面选择手动更新并上传本地固件。使用静态清单时设备仍会向
`CONFIG_OTA_URL` 发送系统信息，保存官方 MQTT 或 WebSocket 配置，因此 ONE-G 的
`latest.json` 不需要包含语音服务凭据。

编译完成后，在工程根目录执行以下命令，在本地生成 `releases/ota/latest.json` 和 `releases/ota/xiaozhi-v2.1.5.bin`。若服务器需要固定文件名，可另加 `--firmware-name xiaozhi.bin`。

```bash
python3 scripts/release/generate_ota_manifest.py \
  --base-url http://120.27.145.121:8090/xiaozhi/AI_Board_V2.1/CAA/OTA/
```

完整的发布步骤见[静态 OTA 发布说明](scripts/release/README_OTA.md)。

## 脚本目录

| 目录 | 用途 |
| --- | --- |
| [scripts/firmware_build/](scripts/firmware_build/) | 构建时生成语言和默认资源，整理 Kconfig 菜单 |
| [scripts/release/](scripts/release/) | 固件编译打包、OTA 清单生成、GitHub Actions 产物下载和版本发布 |
| [scripts/one_g_faces/](scripts/one_g_faces/) | 生成 ONE-G 猫眼、默认表情和哪吒表情 GIF |
| [scripts/acoustic_check/](scripts/acoustic_check/) | 音频调试、声波测试和声波配网 |
| [scripts/ogg_converter/](scripts/ogg_converter/) | MP3 和其他音效文件转换为小智 OGG 格式 |

## 编译烧录

本工程支持 ONE-G ESP32-S3CAM 4G V2.1。板级实现位于
`main/boards/one-g-s3cam-4g-v2.1`，公共驱动和资源位于 `main/boards/common`。

使用 ESP-IDF v5.5.2，在工程根目录执行以下命令。若 SDK 安装在其他位置，
先将 `IDF_PATH` 设为本机的安装目录。使用 VS Code 时，在新目录打开工程，
通过 **ESP-IDF: Select Current ESP-IDF Version** 选择本机安装的 v5.5.2，再打开 ESP-IDF 终端。

复制工程时带上 `sdkconfig`，在目标目录重新生成根目录的 `build/`。
如果已复制旧的 `build/`，先移走它再执行 `idf.py build`。
V2.1 改名前保存的 `sdkconfig` 可直接使用，构建时会映射到 ONE-G 配置项。
设备升级后可继续读取原有的 Wi-Fi、自定义唤醒词和舵机设置。

```bash
source "${IDF_PATH:-$HOME/esp/v5.5.2/esp-idf}/export.sh"

# 首次配置且目标还不是 esp32s3 时执行
# idf.py set-target esp32s3

# 重新生成配置和 CMake 文件
idf.py reconfigure

# 打开 menuconfig
idf.py menuconfig
# 选择: Xiaozhi Assistant → Board Type → ONE-G-ESP32-S3CAM-4G V2.1
# 按 S 保存，按 Q 退出

# 编译
idf.py build

# 烧录
idf.py flash

# 监视串口输出
idf.py monitor
```

## GPIO 引脚分配（V2.1）

| 功能 | 引脚 |
|------|------|
| I2C SDA | GPIO2 |
| I2C SCL | GPIO3 |
| I2S MCLK | GPIO41 |
| I2S BCLK | GPIO42 |
| I2S WS | GPIO40 |
| I2S DOUT | GPIO39 |
| I2S DIN | GPIO45 |
| 显示屏 MOSI | GPIO5 |
| 显示屏 CLK | GPIO4 |
| 显示屏 DC | GPIO6 |
| 显示屏 CS | GPIO7 |
| 显示屏背光 | GPIO8 |
| BOOT 按键 | GPIO0 |
| 音量+按键或铜箔触摸（TOUCH1） | GPIO1 |
| LED | GPIO38 |
| AXP173 IRQ | GPIO46 |
| 4G TX | GPIO43 |
| 4G RX | GPIO44 |
| 摄像头 PWDN | GPIO48 |
| 摄像头 XCLK | GPIO10 |
| 摄像头 D0-D7 | GPIO15, 17, 18, 16, 14, 12, 11, 9 |
| 摄像头 VSYNC | GPIO47 |
| 摄像头 HREF | GPIO21 |
| 摄像头 PCLK | GPIO13 |

> 更多引脚定义请参考 [V2.1 config.h](main/boards/one-g-s3cam-4g-v2.1/config.h)。

## 16 MiB 固件备份

在工程根目录使用已激活 ESP-IDF 环境的终端。按实际连接调整串口。

```bash
# 备份整片 16 MiB Flash
python -m esptool --chip esp32s3 --port /dev/ttyACM0 \
  read_flash 0x0 0x1000000 ./firmware_backup_16MB.bin

# 如需恢复整片备份，确认串口和板型后再执行
idf.py -p /dev/ttyACM0 erase_flash
python -m esptool --chip esp32s3 --port /dev/ttyACM0 \
  write_flash 0x0 ./firmware_backup_16MB.bin
```
