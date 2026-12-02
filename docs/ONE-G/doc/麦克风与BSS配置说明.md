# ONE-G 麦克风与 BSS 配置说明

更新日期：2026-09-09。适用于本项目 `one-g-s3cam-4g` 板型。

## 1. 两种模式如何选择

默认使用混音兼容模式，适用于只接麦克风 1、只接麦克风 2，或两只同时接入。
若两只麦克风固定安装且正常工作，可以启用双麦阵列模式，利用两路独立声音信息进行 SE/BSS 处理。

| 项目 | 混音兼容模式（默认） | 双麦阵列模式 |
|------|---------------------|--------------|
| `ONE_G_DUAL_MIC_ARRAY` | 关闭 | 开启 |
| 物理采音 | 两路混音到通道 0 | 保留两路独立采样 |
| 任意只接一只麦克风 | 按此接法设计，需实测空置接口噪声 | 不作为支持接法 |
| 唤醒前端 | SR，单路混音，无 SE/BSS | SR，双麦 SE/BSS |
| 通话前端 | VC，单路混音，无 SE/BSS | SR，双麦 SE/BSS |
| AFE 输入格式 | `MNR` | `MMR` |
| 发给服务器的语音 | 单声道 | 双麦处理后的单声道 |
| 运算、内存开销 | 相对较低 | 相对较高，实际占用需测量 |

这不是自动检测麦克风插拔的功能。两种模式通过编译配置选择，运行时不会因拔掉一只麦克风自动切换。

## 2. 配置位置

在项目目录运行：

```bash
idf.py menuconfig
```

进入 `ONE-G S3CAM 4G` → `Use dual microphone array (requires both microphones)`。

- 不勾选：默认混音兼容模式。
- 勾选：双麦阵列 SE/BSS，需要两只麦克风都连接正常。

保存退出后重新编译、烧录应用固件生效。该选项不改变眼睛 GIF 资源，无需重新生成素材。
此处模式选择不是 MCP 开关。

## 3. BSS 的优势与限制

BSS 是盲源分离。算法利用两只麦克风收到的不同声音信息，将目标声音与干扰分离。
普通混音会把语音和噪声一起相加；BSS 则有机会改善输出语音的信噪比。
因此在电视、音乐或其他声音干扰下，唤醒和语音识别可能更稳定；远一些说话也可能更清楚。
这些是预期收益，不能保证拾音距离翻倍，也不能保证准确分离所有说话人。

效果取决于麦克风安装位置、两路一致性、外壳声学结构和实际环境。
安静、近距离说话时，提升可能不明显；麦克风接线异常或其中一路失效时，双麦处理效果可能变差。

BSS 不替代 AEC：BSS 用于分离目标声音与干扰，AEC 使用扬声器回送参考消除设备自身播放声。
当前代码在双麦通话中使用 SR AEC，单路混音通话中使用 VC AEC；启用阵列后不能假设回声消除效果与原来完全一致。
设备端 AEC 是否启用还受 `CONFIG_USE_DEVICE_AEC` 和参考输入配置控制。

算法说明参考：[乐鑫 AFE 官方文档](https://docs.espressif.com/projects/esp-sr/zh_CN/latest/esp32/audio_front_end/README.html)。
本项目具体启用项以当前源码及启动日志为准。

## 4. 本板通道与实际数据流

本项目代码按以下板级接线处理，其他硬件需核对原理图，不能仅凭 ADC 型号推断接线：

| 物理 TDM 位置 | 信号 | 重排后位置 |
|--------------|------|------------|
| Slot 0 | 麦克风 1 | 通道 0 |
| Slot 1 | AEC 参考 | 通道 2 |
| Slot 2 | 麦克风 2 | 通道 1 |

混音模式：`[MIC1, REF, MIC2]` → `[MIC1, MIC2, REF]` → `[饱和相加(MIC1+MIC2), 0, REF]`。
AFE 使用 `MNR`，其中 `N` 表示忽略该槽位，并不删除槽位；参考仍在第三路。
饱和相加防止数值溢出，但大声输入仍可能削顶，需实测增益是否合适。

阵列模式：重排后保持 `[MIC1, MIC2, REF]`，以 `MMR` 喂入双麦前端，不再提前混音或清零第二路。
通话管线关闭 WakeNet，唤醒由独立的唤醒管线负责。

## 5. 日志与实机验证

在当前两麦加参考、设备端 AEC 开启的配置下，进入对话应看到以下关键字段之一：

```text
# 混音兼容模式
AFE type=VC, input_format=MNR, mic_num=1, ref_num=1, se_init=0, aec_init=1, wakenet_init=0

# 双麦阵列模式
AFE type=SR, input_format=MMR, mic_num=2, ref_num=1, se_init=1, aec_init=1, wakenet_init=0
```

唤醒日志中混音模式应为 `MNR, mic_num=1, se_init=0`，阵列模式应为 `MMR, mic_num=2, se_init=1`。
日志确认配置生效，不等于声学效果已经验证。

建议在相同音量、距离、摆放和背景声条件下比较两种模式：

1. 混音模式分别验证只接 MIC1、只接 MIC2、两只都接的唤醒和对话，并留意空置接口噪声。
2. 阵列模式连接两只正常麦克风，测试安静环境与有背景干扰时的唤醒成功率和识别准确度。
3. 设备播放时分别测试不说话是否误打断、说话能否打断，以及输出是否出现明显失真。
4. 连续进行多次唤醒与对话，观察是否再次出现持续的 `Ringbuffer of AFE(FEED) is full`。

当前验证范围：两种模式相关源文件编译检查通过；单麦接法、BSS 提升幅度、CPU/内存开销及回声效果尚未完成实机对比验证。

## 6. 实现位置

- `main/Kconfig.projbuild`：`ONE_G_DUAL_MIC_ARRAY` 开关，默认关闭。
- `main/audio/codecs/box_audio_codec.cc/h`：通道重排、混音或独立双麦输出。
- `main/audio/audio_codec.h`：向上层报告输入是否已经混音。
- `main/audio/wake_words/afe_wake_word.cc`：按实际输入选择唤醒通道及 SE。
- `main/audio/processors/afe_audio_processor.cc`：选择通话 SR/VC、通道格式及 SE。

## 7. 自定义唤醒词的模型配置

选择 `Multinet model (Custom Wake Word)` 后，还需在 `idf.py menuconfig` 的
`Component config` → `ESP Speech Recognition` → `Chinese Speech Commands Model`
中选择中文 MultiNet 模型，不能保留 `None`。
例如“小欧”对应 `CUSTOM_WAKE_WORD="xiao ou"`，显示文字为“小欧”。
仅选 WakeNet 的“你好小智”模型不能满足 MultiNet 自定义唤醒词的要求。

当前 ESP32-S3 配置采用 `chinese recognition (mn5q8_cn)`：

```text
CONFIG_USE_CUSTOM_WAKE_WORD=y
CONFIG_SR_MN_CN_MULTINET5_RECOGNITION_QUANT8=y
```

与当前 21 个动态眼 GIF、字体一起打包，验证生成资源镜像为 8,146,748 字节，
当前分区已调整为每个 APP 约 3.2 MiB（按 64 KiB 向下对齐为 3.1875 MiB）、
assets 9.5 MiB（9,961,472 字节）。以上资源包剩余约 1.73 MiB；
更换更大模型或增加素材后需要重新检查镜像大小。

16 MiB Flash 的 `partitions/v2/16m.csv` 当前布局：

| 分区 | 起始地址 | 大小 |
|------|----------|------|
| ota_0 | `0x20000` | 3264 KiB（3.1875 MiB） |
| ota_1 | `0x350000` | 3264 KiB（3.1875 MiB） |
| assets | `0x680000` | 9.5 MiB |

从旧分区布局升级时，需通过串口完整烧录新分区表、OTA 初始数据、应用和资源（`idf.py flash`）。
只做应用 OTA 不会迁移分区表和资源地址；不要继续使用旧地址 `0x800000` 或 `0x720000` 手动烧录 assets。
NVS 的地址与大小保持不变，无需为此次调整执行整片擦除。

首次从 WakeNet 切换到 MultiNet，需要重新编译并同时烧录应用与 assets 分区（`idf.py flash`），
仅下载应用固件不会更新模型和唤醒词配置。资源生成已验证，实际唤醒效果仍需实机测试。
自定义唤醒使用独立的 `CustomWakeWord` 实现，目前已接入 SR AFE：
混音模式为 `MNR`；阵列模式为 `MMR`，使用双麦 SE/BSS。
自定义唤醒关闭 WebRTC NS：当前 ESP-SR 提示它可能降低命令词识别准确率。
有回声参考时启用 AEC，关闭 WakeNet，由 AFE 输出单声道音频送入 MultiNet。
按 MultiNet 实际帧长重新组帧，不通过 VAD 丢弃短词开头，也不自动修改唤醒词和阈值。

启动时检查 `Custom wake AFE: format=..., mics=..., SE=..., AEC=..., NS=...`。
每累计处理约 10 秒音频，输出 `MultiNet input (AFE): rms=... peak=... clipped=...%`：
RMS 表示前端处理后的平均能量水平，peak 是峰值，clipped 是接近 16 位满量程的样本比例。
这些数据用于排查静音、弱信号和输出削顶，不能代替原始音频录音；AFE 前已发生的失真不一定会反映在输出削顶比例中。
当前仅完成编译检查，接入 AFE 后的唤醒成功率、误触发率及资源开销需实机验证。

### 自定义 AFE 栈溢出修复

实机日志确认接入 AFE 后出现 `A stack overflow in task audio_input`，导致循环重启。
启用自定义唤醒时，`audio_input` 栈从原来的 4/6 KiB 调整为 16 KiB，
并每 10 秒记录 `audio_input minimum free stack: ... bytes`，用于验证实际栈余量。
本次改动已做源文件编译检查；需完整编译下载后连续测试启动、唤醒、对话及返回待机，
确认无栈溢出，并观察最小剩余栈是否仍有充足余量。
