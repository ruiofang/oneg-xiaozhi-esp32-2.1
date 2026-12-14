# ONE-G 猫眼 GIF 编辑与 USB 烧录

在「屏幕规格」选择 GC9D01 圆屏 160×160（出厂默认）、GC9A01 圆屏 240×240、ST7789 方屏 240×240、ST7789 竖屏 240×320。预览和下载的 GIF 使用所选分辨率。USB 写入使用兼容现有固件的 160×160 GIF，由设备等比缩放到屏幕短边。

用 Chrome 或 Edge 打开 `eye_gif_studio.html`，点击 **导入 GIF / PNG**，选择一个文件。
工具在本机按所选屏幕分辨率等比缩放，留白和透明区域填黑。静态 PNG 转成单帧 GIF。
可用 **下载 GIF** 保存结果，也可选内置模板制作表情。
导入文件最多 16 MB，每边最多 2048 像素。GIF 最多 600 帧，单轮最多 60 秒。

## 版本与屏幕旋转

工具版本为 **v1.1.0**，更新于 **2026-12-14**。在实时预览选择「屏幕旋转」
可设为 0°、90°、180°、270°。90° 和 270° 会对调长方屏导出 GIF 的宽高。
角度同时应用于预览、下载的 GIF 和单个表情的 USB 写入，可用「保存参数」记录。
设备 LCD 的显示方向在设备配网页的「硬件设置」调整。

## 整套资源备份与烧写

- **备份整套资源**读取并校验设备的 `assets` 分区，将包含表情、字体和语音模型的资源包保存成 BIN。
- **烧写资源 BIN**选择已保存的资源文件，确认后通过 USB 写入并校验。请使用匹配当前固件的资源包。
  换用不同固件版本时，应使用该版本配套的完整升级流程。
- 工具在烧写前会备份有效的旧资源，可用 **恢复上次备份** 回退。资源操作只写 `assets` 分区，保留固件与设备设置。

## 启用 USB 写入

使用已启用 **GIF 动态猫眼** 的 ONE-G S3CAM V2.1，电脑通过 USB 数据线连接板载 USB 串口。
如果串口监视器占用了设备，先关闭监视器。程序支持正常启动和按 BOOT 进入下载模式的设备。

首次使用先安装随工具提供的 Python 依赖。

- Windows，在解压目录打开终端。

  ```powershell
  py -3 -m pip install -r requirements.txt
  py -3 eye_gif_usb.py
  ```

- Linux，在解压目录打开终端。

  ```bash
  python3 -m venv .venv
  .venv/bin/python -m pip install -r requirements.txt
  .venv/bin/python eye_gif_usb.py
  ```

在本工程里已有 ESP-IDF Python 环境时，可从项目根目录运行
`./scripts/one_g_batch_flash/start.sh --expressions`。启动器会在本机打开编辑器。
也可把终端显示的 `http://127.0.0.1:…/` 地址粘贴到 Chrome 或 Edge。

1. 导入 GIF 或 PNG，或选择模板，然后在 **写入 ESP32-S3** 里选择 USB 设备和要替换的表情。
2. 点 **写入表情** 并确认。工具读取设备现有资源、备份、替换所选 GIF，然后写入并校验 assets 分区。
3. 设备重启后触发对应表情。例如替换 `happy` 后，服务端下发 `happy` 时即可看到新表情。

同一台电脑上可对同一设备点击 **恢复上次备份**。备份按 USB MAC 保存到
`~/.local/state/one-g-eye-gif/backups`。Windows 的 `~` 是用户主目录。
