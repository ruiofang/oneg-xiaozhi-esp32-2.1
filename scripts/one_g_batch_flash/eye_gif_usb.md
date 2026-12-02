# ONE-G 猫眼 GIF 编辑与 USB 烧录

用 Chrome 或 Edge 打开 `eye_gif_studio.html`，点击 **导入 GIF**，选择一个文件。
工具在本机等比缩放至 160×160，留白填黑。预览后点 **下载 GIF** 保存转换结果。
也可以用内置模板制作一个表情。导入支持不超过 16 MB、每边 2048 像素、
600 帧和单轮 60 秒的 GIF。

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

1. 导入 GIF 或选择模板，然后在 **写入 ESP32-S3** 里选择 USB 设备和要替换的表情。
2. 点 **写入表情** 并确认。工具读取设备现有资源、备份、替换所选 GIF，然后写入并校验 assets 分区。
3. 设备重启后触发对应表情。例如替换 `happy` 后，服务端下发 `happy` 时即可看到新表情。

同一台电脑上可对同一设备点击 **恢复上次备份**。备份按 USB MAC 保存到
`~/.local/state/one-g-eye-gif/backups`。Windows 的 `~` 是用户主目录。
