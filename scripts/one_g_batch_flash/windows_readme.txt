ONE-G S3CAM V2.1 USB 批量烧录

适用系统：Windows 10 / 11 x64。
适用设备：ONE-G S3CAM 4G V2.1（ESP32-S3，16 MB Flash）。

1. 单文件版直接双击 ONE-G-USB-Batch.exe。
   使用 ZIP 版时，解压整个 ZIP，再双击其中的同名 EXE。
   工具已内置运行环境，可离线打开，无需安装 Python 或 ESP-IDF。
2. 工具默认选中 build\xiaozhi.bin，配合包内其余文件可给空白板烧录完整固件。
   有新版完整固件时可点“选择目录”。给已有同分区布局的设备更新时，
   可点“选择文件”并选独立 OTA .bin，工具会更新备用 OTA 槽。
3. 用数据线连接板子的原生 USB-C 下载口。列表出现 MAC 和 COM 口后，
   选中设备并点“烧录所选”。Ctrl / Shift 可多选，默认同时烧录 4 台。
   需要逐台插入时，先点“开始自动烧录”，之后插入的设备会自动排队。
4. “校验通过”表示写入校验完成，工具已触发重启。可点“打开日志”查看
   设备日志和批次结果。日志保存在 %LOCALAPPDATA%\ONE-G\BatchFlash\Logs。

设备排查

• 工具列表为空时，先查看设备管理器的“端口（COM 和 LPT）”。
  若没有对应 COM 口，检查数据线和下载口，再检查 USB Serial（CDC）驱动。
• 若 COM 口被占用，先关闭串口助手、串口监视器等占用程序。
• 若连接下载模式失败，按住 BOOT 再上电或复位，等 COM 口出现后松开 BOOT，
  然后选中该设备重试。

Espressif USB Serial/JTAG 说明
https://docs.espressif.com/projects/esp-iot-solution/en/latest/usb/usb_overview/usb_serial_jtag.html
