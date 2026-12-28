# ONE-G-ESP32S3-CAM-4G-V2.1

> **ESP-IDF 版本要求：≥ v5.4.0**（推荐 v5.5.x，本项目使用 v5.5.2 开发测试）

## 简介

ONE-G-ESP32S3-CAM-4G-V2.1 小智AI聊天机器人控制板套件，支持 WiFi + 4G 双网络模式。

## 硬件配置

| 项目 | 规格 |
|------|------|
| 主控 | ESP32-S3R8 |
| 存储 | 16MB NOR Flash |
| 音频编解码 | ES8311（DAC）+ ES7210（ADC），支持硬件 AEC |
| 麦克风 | 驻极式麦克风 |
| 电源管理 | AXP173（充电 4.2V/780mA（约 800mA），长按 4s 关机，LDO3/LDO4=3.3V 语音芯片供电，LDO2=2.8V 相机供电，相机 1.2V 由板级降压产生） |
| 显示屏 | SPI，支持 GC9D01、GC9A01 和 ST7789，按下表选择分辨率 |
| 摄像头 | GC0308 / GC2145 / OV2640 / OV3660 / OV5640 DVP 自动识别（可选，模组需匹配板级接口与供电） |
| 扬声器 | 4Ω 3W，AXP173 EXTEN 控制功放 |
| 电池 | 3.7V 锂电池 |
| 网络 | WiFi + ML307 4G（双网络可切换） |
| 按键 | 3 个：电源/唤醒键（AXP173 PEK）/ 音量-键（BOOT）/ 音量+键 |
| LED | RGB 指示灯 + 充电指示灯 |

AXP173 没有精确的 800mA 充电档位，本板选择最接近的 780mA。`one_g_s3cam_board.cc` 中 `REG33H=0xC8`：启用充电、目标电压 4.2V、充电电流档位 780mA、终止电流比例 10%。

## 功能特性

- **语音唤醒**：「你好小智」
- **设备端 AEC**：ES8311 + ES7210 硬件回声消除电路 + AFE 软件算法优化
  - AEC 滤波器长度 8，VOIP 高性能模式
  - AGC 自动增益控制，抑制残留回声
  - 播放期间软件残留回声抑制，语音打断灵敏度可配置（默认上行音量25%）
- **双网络模式**：启动时按 BOOT 键切换 WiFi / 4G
- **节能管理**：电池供电时自动休眠/关机，充电时阻止休眠
  - 熄屏待机时保持 Wi-Fi 活跃，唤醒后先恢复背光再建立对话。旧 MQTT 连接失效时会重连一次，失败后回到待机。这会增加待机耗电。
- **电源管理**：相机空闲时保持 LDO2=2.8V 和语音芯片 LDO3/LDO4=3.3V，长按关机由 AXP173 关闭全部输出，关机后仍可充电
- **MCP 工具**：支持 MCP 协议扩展工具
- **OTA 更新**：固件同步官方 OTA 更新（自编译固件需手动更新）

## 按键说明

| 按键 | 短按 | 长按 | 双击 |
|------|------|------|------|
| 电源键（PEK） | 关机时开机；运行时唤醒/打断/停止对话（IRQ22） | 4s 关机 | — |
| BOOT 键 | 音量-10，最低为0（启动时配置或切换网络） | 默认 5 秒松手进配网，10 秒松手恢复出厂 | 切换 AEC 开关（启用设备端 AEC 时） |
| 音量+键 | 音量+10 | 静音 | — |

- 按住 BOOT 达到 5 秒，屏幕显示「现在松手进入配网模式」。此时松手会重启进入配网，并保留已保存的 Wi-Fi 和玩偶参数。
- 冷启动或 USB 复位进入配网时，设备先等待 800 ms 再初始化 Wi-Fi。长按 BOOT 触发的软件重启不增加这段等待。热点 `xiaozhi-xxxx` 从 2.4 GHz 信道 **1、6、11** 中随机选一个启动，带宽为 20 MHz。
- 如果一直没有手机或电脑接入，约 25 秒后热点会尝试换一次信道，名称保持不变。可刷新手机的 Wi-Fi 列表再找一次。只要接入过一次，本次配网就不再主动换信道。若仍搜不到，试用 USB-C 供电，并断电检查外置天线接头。
- 批量测试可在串口筛选 `OneG-AP`。按热点名核对 `channel`（当前信道）、`selected`（目标信道）、`hidden`（正常为 0）、`tx_limit`（驱动回读的功率上限）和 `config_ok`（配置检查结果）。功率上限不能代表手机实际收到的信号强度。打开网页后的 `Portal scan` 日志显示附近路由器扫描结果。
- 配网期间每 5 秒检查一次。连续两次发现热点未启动或首次接入前配置异常时，在空闲状态下最多尝试恢复两次，串口会打印 `AP recovery`。扫描、提交配网、等待重启和固件上传期间暂停恢复。这套检查适用于本板默认的网页配网模式。
- 首次打开配网页时，设备逐信道监听附近路由器的广播，每个信道停留 220 ms。扫描范围不限于热点的三个候选信道。之后可点 **刷新 Wi-Fi 列表** 重新扫描。
- 连接失败时，设备保留配网热点。网页显示失败原因，并保留本页已填内容，可点 **显示密码** 核对，修改后直接点 **连接** 重试。若手机因信道切换暂时断开，重新连上同名热点后可继续配网。
- 设备取得路由器分配的 IP 并保存网络后，网页会显示 **Wi-Fi 连接成功，已保存**。收到网页确认后，设备等待 4 秒再重启。若重启请求未确认，网页可点 **重试重启**。
- 正常启动连上 Wi-Fi 后，屏幕上方显示路由器分配的 IPv4 地址约 15 秒，断线时收起，重新联网时更新。配网热点测试路由器连接期间仍显示配网说明，激活码和 BOOT 操作提示优先。
- 配网热点和设备连接路由器时，Wi-Fi 最大发射功率默认均为 18 dBm。可在配网页面的 **高级选项** 保存自定义值，BOOT 恢复出厂会恢复默认值。
- 继续按住到 10 秒，屏幕切换为「现在松手进入恢复出厂设置」。此时松手会清除已保存的 Wi-Fi、硬件设置和玩偶参数，取消舵机动作并请求舵机扩展板关闭 PWM，随后重启进入配网。四路舵机参数恢复到固件的编译默认值。

可在 `idf.py menuconfig → Xiaozhi Assistant → ONE-G S3CAM 4G` 设置，或直接修改 `sdkconfig` 后重新编译并烧录。配网时长必须小于恢复出厂时长。

```ini
CONFIG_ONE_G_BOOT_WIFI_CONFIG_HOLD_SEC=5
CONFIG_ONE_G_BOOT_FACTORY_RESET_HOLD_SEC=10
```

## 语音打断灵敏度

在 `idf.py menuconfig` → `Xiaozhi Assistant` → `ONE-G S3CAM 4G` →
`Voice interruption sensitivity (语音打断灵敏度, %)` 中调整，或修改 `sdkconfig`：

```ini
CONFIG_ONE_G_VOICE_INTERRUPT_SENSITIVITY=25
```

- 范围为 **1～100**，数值越小，播放期间上传的麦克风音量越低，越不容易触发语音打断。
- 默认 **25** 是较保守的调试起点；仍易误打断可尝试 **15～20**，难以打断时逐步调高。
- 原版固定上传音量为37.5%，设 **38** 可近似恢复；**100** 表示不做额外衰减。
- 仅 V2.1 启用设备端 AEC 时可配置。衰减覆盖播放期间及停止输出后约200ms的尾音窗口，之后恢复正常录音音量。
- 该参数调节 AEC 后送往服务端的音频幅度，实际语音打断仍由服务端判定；不改变 PEK 按键打断或待机唤醒词灵敏度。

修改后重新编译、烧录生效。需要用实际扬声器音量和说话距离试听调整。

## 使用说明

本产品适用于ONE-G 小智 AI 聊天机器人控制板套件。

- 2026/3/18 后已升级为兼容摄像头版本，IO变更固件不再与立创开源版固件通用

## 编译烧录

```bash
# 配置编译目标
idf.py set-target esp32s3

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

新生成配置时，选中 V2.1 会采用 GC9D01、ONE-G、摄像头旋转 180°、
「你好万机」唤醒词、GC2145 800×600 和 USB Serial/JTAG 控制台。
已有 `sdkconfig` 中保存的设置仍可覆盖默认值。发布脚本会先读取目标板型及变体设置，再生成配置。

## 网页修改自定义唤醒词

启用 `Multinet model (Custom Wake Word)` 时，设备热点页面的 **自定义唤醒词** 标签显示当前名称和识别词。按住 BOOT 到配网提示后松手，连接 `xiaozhi-xxxx` 热点并打开 `http://192.168.4.1`。

中文识别词填写无声调拼音，音节以空格分隔，例如名称「你好小欧」对应 `ni hao xiao ou`。点击 **保存并重启**，设备将保存到 NVS，并在启动时把新识别词注册到现有 MultiNet 模型。如果模型拒绝新词，设备会回到资源中的默认唤醒词。

**恢复默认并重启** 和 BOOT 恢复出厂都会清除网页保存的唤醒词。随固件提供的资源包默认使用「你好万机」（`ni hao wan ji`）。
已烧录旧资源包的设备需要写入新版资源分区才能采用新的默认唤醒词。应用 OTA 会保留设备现有的资源包。

## 固件升级与 OTA 设置

在配网模式下连接设备热点，在浏览器打开 `http://192.168.4.1/#firmware`，或点击页面的 **固件升级** 标签。

- **自动更新** 为默认设置。设备联网启动后检查固件 OTA，地址不可用或清单无效时继续启动。
- **手动更新** 跳过开机固件 OTA 检查。两种方式都保留语音服务连接和网页本地上传。
- **固件 OTA 地址** 可直接编辑。留空并保存会重新使用编译默认地址。BOOT 恢复出厂会恢复默认地址和自动更新。
- **上传并校验** 可在设备热点内上传本板的应用固件，例如 `xiaozhi.bin`。如果热点弹窗无法打开文件选择器，请保持热点连接，改用 Safari、Chrome 或电脑浏览器访问上述地址。这个入口只写应用 OTA 分区，分区表、Bootloader 和资源包应通过串口完整烧录。
- 固件按 4 KiB 分块写入，网页按设备确认的字节数显示进度。短时传输失败只重试当前块。热点连接恢复后可在同一页面点击 **继续上传**，设备空闲超过 90 秒后需要重新上传。设备收到全部数据后校验完整固件。
- 设备完成校验后，点击 **重启应用更新**。再次打开配网页面时可查看当前运行版本，网页会在运行版本、分区地址和固件校验标识与目标一致后确认升级生效。

## 待命与聆听提示

GIF 动态单眼、ONE-G、哪吒和矢量眼睛使用以下提示规则：

| 状态 | 文字显示 | 提示音 |
| --- | --- | --- |
| 待命 | 实际出现后 3 秒自动隐藏 | 现有就绪音 `OGG_SUCCESS`，播放一次 |
| 聆听中 | 实际出现后 3 秒自动隐藏 | 现有唤醒音 `OGG_POPUP`，播放一次 |

相同状态的重复刷新不延长显示时间，也不重复播音。切换状态会取消上一条提示的定时器和尚未播放的声音。
开机版本通知先显示，通知结束后再开始待命提示和提示音；激活码、配网信息仍保持常驻并优先显示。
状态提示超时后，字幕消失、通知结束或主题刷新都不会让它重新出现；再次进入该状态时重新提示。

在矢量猫眼、GIF 动态猫眼、哪吒和 ONE-G 模式下，可说「关闭字幕」或「打开字幕」。对应 MCP 工具为 `self.display.set_chat_text`，参数是 `{"enabled":false}` 或 `{"enabled":true}`。用 `self.display.get_chat_text` 查询当前设置。关闭会立即隐藏对话字幕，设置重启后保留，激活码、配网提示和状态通知仍可显示。

音效通过应用主循环播放，聆听状态先完成音频处理初始化，避免初始化清空刚排队的提示音。
原有开机与唤醒入口会跳过重复音效。其他显示类型继续使用原来的提示音行为。

显示时长统一位于 `one_g_face_status.h`；这次复用已有声音和 GIF 资源，无需重新制作资源文件。
上板验证时检查：联网后的待命提示、语音和按键进入聆听、说话结束后再次聆听、退出对话回待命，以及激活码/配网常驻提示。

在项目根目录运行主机状态回归（模拟 LVGL 与音频队列，不操作硬件）：

```bash
python3 main/boards/one-g-s3cam-4g-v2.1/tests/test_status.py
```

安装好工程的 LVGL 和字体组件后，可在电脑上用实际 LVGL 排版检查 IP 在 160、240 圆屏和横竖屏上的显示、重连计时和断线清除。

```bash
cmake -S scripts/one_g_cat_eye_export -B build/eye-host
cmake --build build/eye-host --target test_wifi_address -j4
build/eye-host/test_wifi_address
```

## 网页硬件设置（V2.1）

1. 长按 BOOT 约 5 秒，在配网提示出现后松手。手机或电脑连接 `xiaozhi-xxxx` 热点，打开 `http://192.168.4.1`，进入 **硬件设置**。
2. 按手上的 SPI 模块选择驱动芯片、分辨率和屏幕数量。**屏幕旋转** 可选 0°、90°、180°、270° 或使用固件默认方向。双屏使用相同型号和分辨率，两块屏并联、同步显示并共用旋转角度。矢量猫眼和 GIF 猫眼在单屏显示一对眼睛，在双屏上每块屏各显示一个大眼。
3. 按连接的模块选择 **舵机扩展板（Wi-Fi 联网）** 或 **ML307 4G 模组**。两种模块共用 GPIO43/44（UART1），换线前先断电。舵机扩展板的引脚及连接见[舵机扩展板工程](../../../SERVO_STC32G12K128/SERVO_PWM_STC32G12K128/README.md)。
4. 点击 **保存并重启**。设置断电后仍保留。舵机模式使用已保存的 Wi-Fi，首次使用可从 **Wi-Fi 配置** 添加。4G 模式优先尝试 ML307，连接失败时会自动切回 Wi-Fi。需要再次尝试 4G 时，可在 **硬件设置** 中重新保存。

| SPI 驱动 | 支持的分辨率 |
| --- | --- |
| GC9D01 | 160 × 160 |
| GC9A01 | 240 × 240 |
| ST7789 | 240 × 240、240 × 320 |

`idf.py menuconfig` 中的屏幕、旋转、布局和 UART1 选项决定首次启动和恢复出厂的默认值。
从旧版升级 GIF 猫眼时，首次通过 USB 完整烧录新版应用和资源分区，才能使用两种布局。单独上传应用 `.bin` 会保留旧资源。
若装了和默认值不同的屏幕，仍可按住 BOOT 约 5 秒后松手，连接热点并选择实际型号。

### 网页调节玩偶

**玩偶舵机 → 检测扩展板** 通过 H6 读取 STC 版本和四路实际用途，与主控上次保存的配置比对。该按钮只发送 `info` 和 `ports_get`。进入配网页不会自动执行这项检测。若显示 `20261228-car1`，请升级到 `20261228-car3` 或更新版。`car2` 仅支持单色常亮。若提示未收到回复，检查模块选择、供电及 H6 接线。也可以单独用 [STC USB 调试工具](../../../SERVO_STC32G12K128/SERVO_PWM_STC32G12K128/tools/README.md)检查扩展板。

**玩偶舵机 → 展开通道 → 接口模式** 可逐路选定位舵机（默认）、360° 连续旋转舵机、WS2812 灯带或 IO 输入。灯带默认 60 颗，可设置每路 1～60 颗、单色常亮、流动彩虹或呼吸灯。彩虹自动配色，常亮和呼吸使用所选颜色。初始亮度为 0。动态效果由 STC 本机播放。接地开关闭合读低，松开读高。安装前更新两端固件，按[扩展板接口配置](../../../docs/ONE-G/doc/扩展板接口配置.md)接线和测试。角度和动作参数仅对定位舵机生效。

勾选 **小车模式 · 左右差速** 后分配一左一右或两左两右。360° 舵机可独立调停转点、满速偏移、旋转方向。保存并重启后，重新进入热点选 **小车驾驶**，或打开 [驾驶页](http://192.168.4.1/#drive)。普通热点地址仍先显示 Wi-Fi 配网。驾驶页速度临时有效，按住行驶、松开停车。

展开 **手机遥控 · 局域网 / 蓝牙**，选择网页（默认）或 BLE 串口并设置六位控制码，保存后重启。正常连上 Wi-Fi 且已设置控制码才启动所选服务。启用小车后，手机验证通过直接进入驾驶页，有非车轮通道时可切换到 **外设控制**。首次配网、强制配网和 4G 模组模式均不启动遥控。详见[手机控制、配对和指令表](../../../docs/ONE-G/doc/手机遥控与小车.md)。

1. 设备处于正常运行状态时，按住 BOOT 键直到出现配网提示，然后松手。设备重启进入配置热点，并保留已经保存的 Wi-Fi 记录。如果设备已经在配网模式，可直接连接热点。
2. 手机或电脑连接屏幕上显示的 `xiaozhi-xxxx` 热点，浏览器打开 `http://192.168.4.1`，进入 **玩偶舵机**。
3. 每个标题显示板上引脚、通道和当前用途，例如 **P20 / CH1 / 右脚**。展开后可逐路设置动作幅度、停留时间、运动次数（1 到 10 次），以及用途、反向、角度限位和三点脉宽。**运动后状态** 可选 **保持使能** 或 **解除使能**。用途支持左右手脚、脖子、尾巴、不参与动作，以及自定义用途。
4. 点击 **保存并重启**。网页设置写入设备 NVS 并覆盖编译默认值，断电后仍保留。保存成功后设备会自动重启，优先连接已保存的默认 Wi-Fi。从旧版升级时，已保存的统一动作参数会作为四路的初始值，各路可以继续单独调整。首次使用时，可在同一页面的 **Wi-Fi 配置** 标签配网，连接并保存成功后设备会自动退出热点并重启。

| MCP 工具 | 调用示例 |
| --- | --- |
| `self.servo.get_angles` | `{}`，读各路工作模式、接头和舵机目标角度、用途及启用状态 |
| `self.servo.set_angle` | `{"channel":4,"angle_deg":25}`，单路调试 |
| `self.servo.set_after_motion` | `{"channel":0,"release":true}` 将四路设为解除使能，`{"channel":4,"release":false}` 将 CH4 设为保持使能 |
| `self.doll.move` | `{"target":"hands"}` 动双手，`{"target":"feet"}` 动双脚，`{"target":"all"}` 同时启动所有已分配用途的舵机 |
| `self.doll.move` | `{"target":"neck"}`、`{"target":"tail"}` 或自定义用途名称 |
| `self.servo.get` / `self.servo.set` | 读写原始脉宽及使能掩码 |
| `self.rgb.set` | `{"channel":1,"r":255,"g":0,"b":0,"brightness":10,"effect":2}`，`effect` 为 0 常亮（默认）、1 流动彩虹、2 呼吸灯。亮度 0 关灯 |
| `self.rgb.get` | `{"channel":1}`，读扩展板灯光设定 |
| `self.io.get` | `{"channel":2}`，读输入电平和接地按键状态 |
| `self.car.move` | `{"direction":"forward","speed":25,"duration_ms":600}`，仅小车模式可用。停车传 `{"direction":"stop"}` |
| `self.servo.spin` | `{"channel":3,"speed":-15,"duration_ms":500}`，独立 360° 舵机反转 |
| `self.remote.status` | `{}`，查询实际运行的服务、局域网 URL 或 BLE 名称、内部内存和 PSRAM 余量 |

各路同时开始偏转，随后按各自时长回中和重复。已有动作时，新指令只更新所选通道的动作。每次偏转后回中算一次，最后按各路的运动后状态继续输出或停止 PWM。MCP 调用省略 `amplitude_deg` 时使用各路配置幅度，传入非零值可临时覆盖本次动作的幅度。用 `{"target":"center"}` 可将所有已分配用途的舵机回中。已有自定义用途名为 `all` 时，`{"target":"all"}` 仍按该自定义用途执行。单路 `self.servo.set_angle` 同样应用运动后状态，传 `enabled:false` 可直接关断该路 PWM。

`self.servo.set_after_motion` 保存到与网页共用的设置，从下一次动作生效，重启后保留。CH1–CH4 对应 P20–P23。升级前已保存的运动后状态继续生效。

默认双脚对应 P20/CH1（右脚）和 P21/CH2（左脚）。启用 INFO 级日志时，`OneGServo` 记录扩展板确认的四路 PWM 设定和使能掩码，默认双脚的目标掩码为 `0x03`。

### 手机遥控的资源与验证

- 本工程的 `sdkconfig.defaults.esp32s3` 配置单连接 NimBLE 外设，禁用中心、观察和扩展广播功能，主机动态内存使用 PSRAM。默认日志为 WARN，保留配网热点和扫描诊断。断言保持启用，省略详细断言字符串。应用分区保持 `0x330000`。切换遥控方式需要重启。
- 配网和网页启动前释放预留蓝牙内存。局域网 HTTP 仅提供 `GET /`、`POST /session` 和 `POST /command`，任务栈 4096 字节，最多两个客户端套接字。蓝牙模式不启动此 HTTP 服务。两种方式都复用应用的事件队列处理 UART。配网页继续使用独立的服务器和页面。
- `self.remote.status` 返回 `mode`、`pin_set`、`lan_running`、`ble_running`、可用的 `url` 或 `ble_name`，以及以字节计的 `internal_free`、`internal_min_free`、`psram_free`。网页遥控运行时，查询会在屏幕上再次显示当前 IP。上板后分别在网页和 BLE 模式下测试语音、相机和连续遥控，记录最小内部空闲内存。链接时的静态用量无法代替实测峰值。
- 先在仓库根目录运行 `idf.py build`。运行 `python3 -m unittest discover -s main/boards/one-g-s3cam-4g-v2.1/tests -v` 可检查启动分支和配网服务容量。已安装 Playwright 和 Chromium 时，运行 `node main/boards/one-g-s3cam-4g-v2.1/tests/portal_remote.test.cjs` 可对 BIN 中的配网页、升级流程和遥控页做模拟回归。可通过 `CHROME_BIN` 指定浏览器路径。测试无须连接设备。

## ML307R 重刷后连接恢复（V2.1）

具体代码位置、修改前后对照及其他程序移植方法见 [ML307R 热重启串口恢复移植说明](../../../docs/ONE-G/doc/ML307R_热重启串口恢复移植说明.md)。

V2.1 使用 UART1、GPIO43(TX)/GPIO44(RX) 与模组通信。日志控制台应在
`Component config → ESP System Settings → Channel for console output` 中选择
`USB Serial/JTAG Controller`，secondary 选择 `No secondary console`。
只打开 USB secondary 仍会让主控制台在默认 UART0 的 GPIO43/44 输出启动日志。
本板构建变体已经设置 USB 主控制台；编译会阻止占用模组引脚或 UART1 的控制台配置。

ESP32 烧录/软重启不一定重启 ML307R。上一轮运行后模组可能仍处于 921600 波特率，
并保留未完成的 AT 命令；旧驱动先发 115200 指令、每档只等 20 ms，可能一直停在
`Detecting baud rate...`。公共模块 `main/boards/common/ml307_compat` 对 esp-ml307 3.3.7 应用本地修补：

- 优先探测 921600，保留 115200 等冷启动波特率回退。
- 用前导 CRLF 同步命令行，首轮探测和确认各最多等待 50 ms；失败后的两轮各改为 200 ms。
- `AT+IPR` 切换后验证新波特率，即使旧波特率下没有收到 OK 也可恢复。
- 一轮失败后安全停接收任务、释放串口再重试，LCD 显示“4G串口重试中”。

根 `CMakeLists.txt` 为 V2.1 接入该公共模块。构建时在构建目录生成替代源文件。
升级 esp-ml307 后若源文件哈希变化，需先复核补丁，构建会明确报错提醒。

控制台设置同时影响 bootloader 和应用，更新时需完整烧录。按
[根目录 README 的编译说明](../../../README.md#编译烧录)激活 ESP-IDF 环境，
然后在工程根目录执行以下命令。

```bash
idf.py build
idf.py -p /dev/ttyACM0 flash monitor
```

端口按本机实际设备调整。验证时保持模组供电，重复 ESP32 软复位/重新烧录；日志应依次出现
`Probing modem at ... baud`、`Detected baud rate`、`Detected modem`，然后进入网络注册。
主机回归测试与固件编译不能替代这一实机复测。

## 摄像头型号（V2.1）

在 `idf.py menuconfig → Xiaozhi Assistant → ONE-G S3CAM 4G → DVP camera sensor (摄像头型号)`
选择自动识别（默认）或固定型号 GC0308、GC2145、OV2640、OV3660、OV5640。保存后重新编译并烧录。
自动识别固件可直接更换兼容模组。固定型号只编入并探测所选驱动，仍读取芯片 ID；
选错型号时拍照报错。两种模式均使用对应传感器的时钟、字节序和颜色修正。
`config.json` 的 V2.1 发布变体默认使用自动识别，名称中的 `-ov2640` 用于兼容旧构建名称。
拍照和 JPEG 编码使用当前传感器模式的分辨率。选择 90° 或 270° 时，照片宽高随方向对调。

### 拍照预览和摄像头方向

语音触发拍照后，设备 LCD 会居中预览这张照片 5 秒，然后自动恢复表情或原有界面。
圆形屏幕会按可见区域等比缩放，保留照片四角。照片同时按原流程上传给 AI 分析。

通过 `idf.py menuconfig → Xiaozhi Assistant → ONE-G S3CAM 4G → Camera orientation (摄像头方向)`
选择原始方向、顺时针 90°、180° 或顺时针 270°。V2.1 默认使用 180°。
保存配置后重新编译并烧录，方向同时应用于 LCD 预览和上传的照片。
例如，摄像头画面上下颠倒时选择 180°。
GC2145 和 OV5640 保持当前已配置的 800×600 采集及输出；其他型号按下表输出。
V2.1 的 GC2145 DVP 默认格式为 RGB565 800×600 20fps，
`config.json` 的所有发布变体也使用此设置。

| 型号 | 7 位 SCCB 地址 | 应用输出 | 工作 XCLK |
|------|----------------|----------|-----------|
| GC0308 | 0x21 | YUV422 640×480 | 20 MHz |
| GC2145 | 0x3C | RGB565 800×600 | 20 MHz |
| OV2640 | 0x30 | YUV422 640×480 | 20 MHz |
| OV3660 | 0x3C | YUV422 640×480 | 20 MHz |
| OV5640 | 0x3C | YUV422 800×600 | 20 MHz（参考驱动时钟配置） |

自动模式拍照时由 `esp_video` 遍历驱动并读取芯片 ID；地址相同也会继续核对型号。
探测使用板级 20 MHz 时钟，识别后按驱动格式选择工作时钟；OV5640 的 800×600 YUV422
模式单独采用参考驱动的 20 MHz 时钟配置。
使用驱动默认的 YUV422/RGB565 格式；OV2640 的 YUV422 模式保持原生 YUYV 字节序，
清除并读回校验 DSP `IMAGE_MODE[0]` 和 `CTRL0.VFIRST[4]`；GC2145 的 RGB565 单独修正字节序。
请关闭全局像素字节交换，由型号专用处理设置正确的顺序。
未列出的型号需要另行适配驱动、输出格式及模组接口，不能仅靠扫描地址使用。

### OV2640 YUV422 顺序与自动白平衡

当前 VGA 模式仍为 640×480 YUV422，应用预览和软件 JPEG 都按 `Y0 U Y1 V`（YUYV）读取。
旧兼容代码强制 DSP bank `0xFF=0x00` 下的 `IMAGE_MODE(0xDA)=0x01`，与此读取顺序不符。
只清除 `0xDA[0]` 还不足以确定 U/V 顺序：`CTRL0(0xC2)[4]` 也必须为 0。
现在仅对 OV2640 + YUV422，在最终 sensor format 初始化之后逐项读改写并回读校验：

- `0xDA[0]=0`、`0xC2[4]=0`：YUYV；
- `0xC3[3:2]=11`：启用 AWB 计算和白平衡增益；
- `0xC7[6]=0`：自动白平衡。

其余位保留，包括镜头校正、gamma 和曝光设置；SCCB 读写失败或读回不符会停止初始化。
依据为 Espressif 提供的 [OV2640 数据手册第 17–18 页、表 12](https://dl.espressif.com/dl/schematics/Camera_OV2640.pdf)。
日志同时记录四个寄存器修改前后的实际值，前缀为：

```text
OV2640 YUYV/auto WB verified: DA=... C2=... C3=... C7=...
```

当前表的 AWB、色彩矩阵和 gamma 与参考 `esp32-camera` 基本一致；以上修正完整约束输出格式和
自动白平衡状态，尚不能据此断定偏黄原因。不要再把“开启字节交换”等同于“开启 YUYV”。

### GC2145 SVGA 白平衡与色彩矩阵

用户确认 OV2640/GC2145 的屏幕预览和上传照片均偏黄，增加等待后没有改善。
已撤回额外预热等待，恢复原来的丢两帧、取第三帧流程。

GC2145 当前 `esp_cam_sensor` 1.5.2 的 SVGA 表与板级参考 `esp32-camera` 的 AWB、色彩矩阵
存在差异。`camera_compat/apply_color.cmake` 现在仅替换 GC2145 800×600 初始化表中的这两段，
采用完整参考序列（AWB 197 次寄存器写入，色彩矩阵 21 次）。替换发生在正常复位初始化之前，
避免先加载旧 AWB 查找表后叠加新表而留下旧条目；不增加第二次初始化或拍照等待。

补丁在构建目录生成驱动副本和设置头文件，不修改 `managed_components` 或已安装的 SDK。
它保留 RGB565 800×600、后续 SVGA 统计窗口、原 LSC/gamma、`FA=0x10` 时钟修复、DMA 修复和
专用字节交换。GC0308、OV5640 及其他 GC2145 模式不使用此色彩表替换。
初始化后回读关键固定寄存器；成功日志为：

```text
GC2145 reference AWB/CC verified: RGB565 800x600, native timing preserved
```

新增构建钩子后先执行 `idf.py reconfigure` 再编译。源文件 SHA256 校验不符会停止配置，
升级 `esp_cam_sensor` 时需先核对新表，不能跳过校验直接套用。
实现和主机校验说明见 [camera_compat/README.md](camera_compat/README.md)。
这些源代码和寄存器模拟检查不能证明实机颜色已恢复；烧录后仍需用相同场景、红绿蓝白物体复查
预览及上传照片。

### 已实拍验证的两个注意点（2026-09-23）

用户已先后确认 **GC2145 和 OV5640 均可正常拍照**。以下记录对应本板当前模组、
ESP-IDF 5.5.2 和 `esp_cam_sensor` 1.5.2，作为后续修改与升级的回归基准。
两款都保留 **800×600 原始采集及输出**；不要重新强制统一为 640×480，
也不要只改帧的宽高或截短缓冲区来处理错位，行跨度必须与传感器实际输出一致。

#### 1. GC2145：时钟分频和 RGB565 字节序要分别保留

此前表现为花屏、横线、撕裂或错位。兼容设置参考
[`docs/webserver_camera` 的 GC2145 寄存器表](../../../docs/webserver_camera/managed_components/espressif__esp32-camera/sensors/private_include/gc2145_settings.h)：
应取初始化表**末尾**的 `FA=0x10`，不能误用前面曾写入的 `FA=0x00`；
当前 `esp_cam_sensor` 模式表仍为 `FA=0x00`。

- 保持 XCLK 20 MHz、RGB565 800×600 模式（`CONFIG_CAMERA_GC2145_DVP_IF_FORMAT_INDEX_DEFAULT=2`）。
- [`ApplyGc2145ReferenceClock()`](../common/esp32_camera.cc) 先选 `FE=0x00` 页，
  再写 `FA=0x10` 并读回校验；失败时停止初始化。这一项处理采集时钟。
- 保留仅针对 GC2145 的 RGB565 字节交换。这一项处理像素字节序，不能替代时钟修正；
  不要改成所有传感器统一交换，以免破坏其他型号的 YUV422。

#### 2. OV5640：完整时钟、VSYNC 极性和 YUYV 顺序必须一起匹配

此前表现为横向撕裂、错位和彩色噪点。800×600 YUV422 模式参考
[`docs/webserver_camera` 的 OV5640 驱动](../../../docs/webserver_camera/managed_components/espressif__esp32-camera/sensors/ov5640.c)：
采用非 JPEG SVGA 路径的完整 PLL/分频配置 `set_pll(false, 10, 1, 2, false, 1, true, 2)`，
在 20 MHz XCLK 下计算得到的 PCLK 为 10 MHz。原模式表在 24 MHz XCLK 下按寄存器计算
约为 28 MHz；这里记录的是计算值，不是实测时钟或帧率。

| 必须保留的配置 | 防止再次踩坑 |
|----------------|--------------|
| XCLK 20 MHz + 完整参考 PLL/分频组合 | 不要仅改 XCLK 或某一级 PCLK 分频；保持传感器内部处理与输出时钟的配套关系 |
| `0x4740=0x21` | VSYNC 极性与参考驱动及接收端匹配，不能恢复成当前组件表中的 `0x20` |
| `0x4300=0x30`、`0x501F=0x00` | 输出 YUYV；`0x31` 实际为 YVYU，组件表中称其为 YUYV 的注释有误，不能照注释恢复 |
| YUV422 800×600（默认格式索引 0） | 保持原始尺寸；当前组件的 RGB565 格式项仍引用 YUV422 寄存器表，不能靠切换该项解决花屏 |

具体寄存器值以 [`ApplyOv5640ReferenceTiming()`](../common/esp32_camera.cc) 为准，逐项写入并读回
校验，任一项失败便停止初始化。覆盖条件限定为 `OV5640 + YUV422 + 800×600`。
模式表名称仍可能包含 `24Minput` 和 `10fps`，实际工作时钟以 `working XCLK` 和
`OV5640 webserver timing verified` 日志为准。两款模式名称中的帧率都是原表标签，
覆盖时钟后的实际帧率需实测。

### 两款共同需要保留的采集修正

两款传感器的寄存器覆盖都必须放在**最后一次 `esp_cam_sensor_set_format()` 之后、
`VIDIOC_STREAMON` 之前**，否则模式初始化会覆盖修正。保持全局
`CONFIG_CAMERA_SENSOR_SWAP_PIXEL_BYTE_ORDER` 和 `CONFIG_XIAOZHI_ENABLE_CAMERA_ENDIANNESS_SWAP`
关闭，使用上面的型号专用处理。

ESP-IDF 5.5.2 的 DVP DMA 对齐修正保存在板级 `camera_compat/`，仅在本板构建中替换对应源文件。
原驱动以 4092 字节分段，无法保持当前 PSRAM DMA 的 64 字节对齐；回移上游逻辑后使用
4032 字节分段，并在接收前同步缓存。无需修改安装目录中的 ESP-IDF 或 `managed_components`。
保留根 `CMakeLists.txt` 对 `camera_compat/apply.cmake` 的引用；升级 ESP-IDF 后此补丁会跳过，
须对照上游确认 DMA 对齐与缓存修正是否已包含，再实拍验证。详见
[`camera_compat/README.md`](camera_compat/README.md)。
注意：该 IDF 驱动对 RAW 图像上报的是配置帧大小，`bytesused` 正确并不能证明采集内容完整。
每次相机释放时还会释放独立的原始帧副本，避免连续拍照累积占用 PSRAM。

此版本初始化应出现以下日志（前两行根据实际型号只出现对应的一行），
后续修改或升级时仍需实拍复查撕裂、横线、错位和颜色，不能只凭编译通过或日志正常验收：

```text
GC2145 webserver reference clock: FA=0x00 -> 0x10 (verified)
OV5640 webserver timing verified: XCLK=20 MHz, PCLK=10 MHz (calculated), VSYNC=0x21, YUYV=0x30
Camera native frame: sensor=800x600 output=800x600 (no scaling)
ONE-G DVP DMA alignment fix: node=4032 bytes, PSRAM alignment=64 bytes
```

更新已有固件配置并编译：

```bash
idf.py reconfigure
idf.py build
```

硬件验收时断电更换兼容模组，再烧录并连续拍照两次。日志应出现该型号驱动的
`Detected Camera sensor`、`Detected DVP format` 和 `Camera init success`，
同时确认照片内容和颜色正常。轮询未安装型号时可能出现 SCCB/ID 探测错误，
应以最终成功识别和照片结果为准；若所有型号都失败，检查模组、排线、PWDN 和供电。

### RGB565 拍照的 JPEG 内存占用

GC2145 采集及预览仍为 RGB565 800×600；OV5640 仍按上述 YUYV 模式采集。
不要删除 YUYV 支持或直接把其格式标记改成 RGB565，否则会破坏 OV5640 的颜色。
上传给识图服务的文件仍为 JPEG。

若日志已出现 `Camera init success`，随后报 `alloc/convert input failed`，应检查编码内存：
旧路径把 GC2145 整帧转成 RGB888，额外需要 1,440,000 字节，尚未计入 JPEG 输出。
软件编码现在对宽度为 16 的倍数、高度为 8 的倍数的 RGB565 图像使用 4:2:2 分块输入；
800×600 按每次 8 行转换，复用 19,200 字节的对齐缓冲，75 块恰好覆盖整张图。
分辨率和 RGB565 字节序不变；JPEG 色度采样从 4:2:0 改为 4:2:2，压缩文件大小可能略增。
使用当前 `esp_new_jpeg` 0.6.1 的分块接口时必须按完整 MCU 行输入，不能套用示例中的
`image_size / block_size` 截断方式处理 600 行的 4:2:0 图像。
不满足对齐条件的截图保留原整帧编码路径，其他输入格式保持原转换路径。

JPEG 输出仍需要完整缓冲，上传回调再按最多 4096 字节复制到有界队列。
回调分配或编码失败时关闭当前 HTTP 请求并报告 `Camera JPEG encoding failed`，
不再提交空图片后用服务器 HTTP 500 覆盖本地故障。主机回归命令：

```bash
bash main/display/lvgl_display/jpg/tests/run_host_tests.sh
```

实机复测应包含连续拍照、GC2145 800×600 图像底部和颜色检查，以及更换 OV5640 后拍照。
GC2145 预期新增日志：`RGB565 JPEG block input: 800x600, scratch=19200 bytes, subsampling=422`。
主机模拟测试不代表已验证设备端 JPEG 编码、可用内存或服务器识图结果。

## GPIO 引脚分配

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
| 音量+按键 | GPIO1 |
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

> 更多引脚定义请参考 [config.h](config.h)。

## 固件备份

按[根目录 README 的编译说明](../../../README.md#编译烧录)激活 ESP-IDF 环境，
在工程根目录执行以下命令。按实际连接调整串口。

```bash
python -m esptool --chip esp32s3 --port /dev/ttyACM0 read_flash 0x0 0x800000 ./firmware_backup.bin
# 恢复备份前确认串口和板型
idf.py -p /dev/ttyACM0 erase_flash
python -m esptool --chip esp32s3 --port /dev/ttyACM0 write_flash 0x0 ./firmware_backup.bin
```
