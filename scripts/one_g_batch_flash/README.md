# ONE-G S3CAM V2.1 USB 批量烧录

单独制作或更换动态猫眼 GIF 可用 [桌面应用](eye_gif_desktop.md) 或 [浏览器与 USB 启动器](eye_gif_usb.md)。支持缩放留黑、位置微调、ST7789 横屏和表情清单一次写入。

适用板型为 **ONE-G S3CAM 4G V2.1（ESP32-S3，16 MB Flash）**。使用板子的原生 USB-C 下载口，支持给空白板写入完整固件，也支持给同分区布局的设备更新。

## Windows 10 / 11 x64

双击单文件版 `ONE-G-USB-Batch.exe`。程序启动时会在临时目录展开内置的 Python、Tk、esptool 和完整固件，正常退出时清理该目录。使用 ZIP 版时，先解压整个目录，再双击其中的同名 EXE。Windows 设备列表显示 COM 口，日志保存在 `%LOCALAPPDATA%\ONE-G\BatchFlash\Logs`。连接设备和选择固件的操作参见 [Windows 使用说明](windows_readme.txt)。

在 Linux 打包工位可从工程根目录执行下面的命令。打包需要有 `start.sh` 所需的 Python 环境，以及 Go 1.21+、msitools（提供 `msiextract`）、curl、zip、unzip 和 pip。构建时从 python.org 和 PyPI 下载 Windows 运行时组件。

```sh
bash scripts/one_g_batch_flash/build_windows.sh build ../DIY_TOOL
bash scripts/one_g_batch_flash/build_windows_exe.sh ../DIY_TOOL/ONE-G-USB-Batch-windows-x64.zip ../DIY_TOOL/ONE-G-USB-Batch-Windows
```

## Linux x86_64 单文件

进入工具包的 `ESP32` 目录，运行 `./ONE-G-USB-Batch --check` 核对内置完整固件的版本、运行标识和五段地址。运行 `./ONE-G-USB-Batch` 打开主界面，无需另装 Python。若解压后执行权限丢失，先运行 `chmod +x ONE-G-USB-Batch`。

在 Linux x86_64 打包工位上，使用下文的源码环境并安装 PyInstaller。打包从工程根目录执行，传入完整编译目录和输出目录。脚本核对封装的每段固件、烧录桩和成品自检摘要。

```sh
python3 -m pip install -r scripts/one_g_batch_flash/requirements.txt "pyinstaller==6.15.0"
python3 scripts/one_g_batch_flash/build_linux.py build dist/ONE-G-USB-Batch-Linux
```

## 使用

1. 先按对应系统的步骤启动。单文件版默认使用内置完整固件，界面顶部显示版本和运行标识。若只更新应用，请从包内 `OTA/` 选择独立 BIN，确认显示 **OTA 应用更新**。默认完整烧录会写入资源分区，请先备份自制表情。在工程内运行 `bash scripts/one_g_batch_flash/start.sh` 会选中工程的 `build/xiaozhi.bin`。
2. 点 **选择文件** 可直接选发布的 OTA `.bin`。工具读取设备分区表，写入备用 OTA 槽，校验后更新启动槽位，保留原应用、NVS 和资源包。空白板首次烧录请选择完整编译目录，或选择其中的 `xiaozhi.bin` 或 `xiaozhi.elf`。选 ELF 时，工具会核对同目录 BIN 里记录的 ELF SHA-256。完整编译目录有标准的 Bootloader、分区表、初始 OTA 数据及资源文件即可烧录，`flasher_args.json` 可选。开始批次时会复制一份固件，确保整批使用同一套文件。默认并行数为 4，可设 1 至 16。
3. 插上本型号设备后，列表会显示已连接设备。选中设备并点 **烧录所选**，可直接提交任务。按住 Ctrl 或 Shift 可多选。需要边插边烧时，点 **开始自动烧录**，之后插入的设备自动排队。开启自动烧录时已经连接的设备继续显示，可随时手动选中烧录。
4. 每台显示独立的 MAC、串口、进度和结果。窄窗口可横向滚动设备表格，选中一台设备可在表格下方滚动查看完整结果。**校验通过** 表示工具收到所有段的 Flash 哈希校验结果，并已发送重启。看到结果后可拔下设备并插下一台。同一批次以 MAC 去重，串口改名或烧录后 USB 重新枚举时仍按同一台处理。
5. 失败时修正连接，再选中该设备点 **烧录所选** 即可重试。点 **停止自动烧录** 后，已排队的设备继续，结束后可更换固件并开始新批次。**打开日志** 可查看每台设备的日志和批次 CSV 结果。

按住 **BOOT** 上电或复位，USB 串口出现后松开 **BOOT**，然后在列表中选中设备烧录。工具会先探测 ROM 下载模式，探测到后直接连接。普通开机的设备可由工具自动切入下载模式。校验完成后使用看门狗复位，让芯片重新采样 BOOT 引脚以正常启动。

自动烧录会等新插入的 USB 串口稳定后再连接。写入前如果握手超时，工具会按同一个 MAC 重新识别串口并重试一次。连接状态会显示探测、自动复位或重试。最终仍失败时，可按 BOOT 上电后选择该设备重新烧录。

两种烧录都保留 NVS 的 Wi-Fi、舵机及其他保存设置。工具会检查目标芯片、Flash 容量及 USB 序列号，USB 标识无法区分使用相同芯片的其他板型，因此烧录期间只插目标板。成功状态对应写入校验和重启指令，设备启动后的业务功能需在板上确认。

在工程根目录可用命令行预选文件。加 `--check` 可先查看固件摘要以及烧录方式。

```sh
bash scripts/one_g_batch_flash/start.sh --firmware build/xiaozhi.elf
bash scripts/one_g_batch_flash/start.sh --firmware releases/ota/xiaozhi-v2.1.5.bin --check
```

## 发布猫眼 GIF 工具

将新版整理为 `ONE-G-GIF-v主版.次版.修订版` 目录，内含 `Windows-x64/ONE-G-GIF`、`Linux-x86_64/ONE-G-GIF` 和 `ONE-G-GIF-USB`。三份编辑器 HTML 应一致，标题中的版本号与目录名一致。新版目录与 `DIY_TOOL` 放在同一文件系统中。

在工程根目录运行以下命令。使用含 PySide6 6.10、PyInstaller 6 和 requirements.txt 的 Python 3.10 环境。Windows 构建另需 Go 及已有的 ONE-G Windows 嵌入式 Python 运行库。发布前将 USB 版的 HTML、eye_gif_usb.py、flash_core.py、requirements.txt 和使用说明放入同级 ONE-G-GIF-USB 文件夹。

```bash
stage=build/ONE-G-GIF-v1.3.0
python3 scripts/one_g_batch_flash/build_eye_gif.py "$stage"
python3 scripts/one_g_batch_flash/build_eye_gif.py "$stage" --windows-runtime "../DIY_TOOL/历史备份/ONE-G-GIF-v1.2.1/Windows-x64/ONE-G-GIF/runtime"
python3 scripts/one_g_batch_flash/publish_eye_gif.py "$stage"
```

脚本会生成三份压缩包及 `SHA256SUMS.txt`。已有压缩包时直接校验，核对包内编辑器后再发布。成功后，`DIY_TOOL` 下版本号更低的 `ONE-G-GIF-vX.Y.Z` 目录自动移入 `DIY_TOOL/历史备份`，同名备份追加序号。其他工具和固件不动。新版已放入 `DIY_TOOL` 时，省略路径即可校验最高版本并归档旧版。可用 `--root` 指定其他交付目录。

## Linux 源码环境

本机已有兼容 ESP-IDF Python 环境时，启动脚本会自动使用。新工位需要 Python 3.10 或更高版本及 Tkinter。Ubuntu/Debian 的 Tkinter 和虚拟环境包分别为 `python3-tk` 和 `python3-venv`。首次设置可在工具目录运行：

```sh
python3 -m venv .venv
.venv/bin/python -m pip install -r requirements.txt
bash start.sh
```

如提示无法访问 `/dev/ttyACM*`，关闭占用该串口的监视器，然后检查当前用户是否有串口读写权限。多个设备接在一个集线器上时，使用带独立电源的 USB 集线器。其他 USB 转串口芯片需要对应板型的独立配置。

Espressif 文档说明了原生 USB 自动下载、下载模式的复位行为及 USB 序列号。 [USB Serial/JTAG 控制台](https://docs.espressif.com/projects/esp-idf/en/stable/esp32s3/api-guides/usb-serial-jtag-console.html) · [esptool v4 高级选项](https://docs.espressif.com/projects/esptool/en/release-v4/esp32s3/esptool/advanced-options.html) · [设备 USB 序列号](https://docs.espressif.com/projects/esp-iot-solution/en/latest/usb/usb_overview/usb_device_const_COM.html)
