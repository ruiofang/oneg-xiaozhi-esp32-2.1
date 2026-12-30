# ONE-G Ubuntu 蓝牙遥控

适用于 Ubuntu 22.04 x86_64 桌面，需有可用的蓝牙适配器。发行包已内置控制页和 Python 运行环境。

1. 在主控配网热点的「玩偶舵机 → 手机遥控」选择「蓝牙 BLE 串口」，保存并重启。等主控连上 Wi-Fi，断开手机等其他客户端。
2. 开启 Ubuntu 蓝牙。解压后，在工具包根目录运行 `./ONE-G-BLE`，或执行 `bash start_ble_linux.sh`。如执行权限丢失，先执行 `chmod +x ONE-G-BLE`。
3. 在自动打开的本机页面点「扫描设备」，选择自己的 `ONE-G-xxxx`，输入当前六位控制码，点「配对并连接」。初始码为 `123456`。程序通过系统蓝牙配对并读取配置，不需要开启浏览器的 Web Bluetooth 功能。
4. 先架空车轮。新配置默认 50%，可先调低。松开方向键停车，看到「已保存」后再断开。关闭本机页面会释放蓝牙连接并退出程序。

如浏览器没有自动打开，执行 `./ONE-G-BLE --no-browser`，在这台电脑打开终端打印的临时网址。只保留一个遥控窗口。配对失败时检查主控模式、控制码和其他客户端，再重新扫描。

`./ONE-G-BLE --check` 用于离线自检。`./ONE-G-BLE --read-config` 仅配对、读取 CFG 并断开，不发运动指令。

## V2.1.5 震动控制

主控在配网热点保存震动通道和单次时长，扩展板使用 STC `20261229-vib1`。连接后在 **外设控制** 选择对应通道，点 **震动一次** 或 **停止震动**。例如 `CFG HIII 0` 表示 CH1 为震动模块，其余三路为输入，小车模式关闭。若旧工具无法识别 `H`，请使用与本版配套的控制页和蓝牙工具。

## 从源码运行

在 ubuntu_ble 目录的 Python 3.10 虚拟环境中，执行 `python3 -m pip install -r requirements.txt` 和 `python3 ubuntu_ble.py`。从项目源码构建单文件时安装 PyInstaller 6.15，然后执行 `bash build_ubuntu.sh dist`。从独立包构建时执行 `bash build_ubuntu.sh dist ../ONE-G-手机遥控.html`。
