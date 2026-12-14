# ONE-G 猫眼 GIF 桌面应用

在「屏幕规格」选择 GC9D01 圆屏 160×160（出厂默认）、GC9A01 圆屏 240×240、ST7789 方屏 240×240、ST7789 竖屏 240×320。预览和下载的 GIF 使用所选分辨率。USB 写入使用兼容现有固件的 160×160 GIF，由设备等比缩放到屏幕短边。

## 启动

- Windows x64，完整解压后双击 `ONE-G-GIF.exe`。
- Linux x86-64，完整解压后运行目录里的 `ONE-G-GIF`。此包基于 Ubuntu 22.04 构建。

工具包包含所需运行库。在同一个窗口中可编辑模板、导入 GIF 或 PNG 并保存为 GIF、通过 USB 写入表情。

## 更换设备表情

1. 用 USB 数据线连接已启用 **GIF 动态猫眼** 的 ONE-G S3CAM V2.1。如果串口监视器占用该口，先关闭监视器。
2. 点击 **导入 GIF / PNG** 或从模板开始制作。工具会按所选屏幕分辨率等比缩放，留白和透明区域填黑，静态 PNG 转成单帧 GIF。可先预览，再用 **下载 GIF** 保存到电脑。
3. 在 **写入 ESP32-S3** 里选中设备和要替换的表情，点击 **写入表情**。工具备份当前资源，替换目标 GIF，写入并校验资源分区。
4. 设备重启后触发对应表情。例如替换 `happy` 后，服务端下发 `happy` 时会播放新的 GIF。

可以用 **恢复上次备份** 恢复这个设备的原资源。备份按 USB MAC 保存到用户主目录下
的 `.local/state/one-g-eye-gif/backups`。

## 从源码运行

在项目根目录运行以下命令，使用 Windows 时可把 `python3` 换成 `py -3`。

```sh
python3 -m pip install -r scripts/one_g_batch_flash/requirements.txt PySide6==6.10.0
python3 scripts/one_g_batch_flash/eye_gif_desktop.py
```
