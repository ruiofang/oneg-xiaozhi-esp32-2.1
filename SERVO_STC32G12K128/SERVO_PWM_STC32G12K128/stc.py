#!/usr/bin/env python3
"""Linux build and Linux/Windows USB ISP commands for the STC32G12K128 servo board."""

import argparse
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import time

from native.build import LOCAL_SDCC, PROJECT, build


CODE_BASE = 0xFF0000
CODE_LIMIT = 0x1000000
DEVICE_ID = 0xF7E3
IRC_HZ = 24_000_000
USB_ID = (0x34BF, 0x1001)
CDC_USB_ID = (0x34BF, 0xFF02)
CONTROL_KEY = b"\x5a\xa5"
REPORT_SIZE = 64
FLASH_BLOCK_SIZE = 64
DEFAULT_HEX = PROJECT / "build" / "native" / "servo_pwm.hex"
APP = "ONE-G-STC32G12K128"
USB_SYSFS = Path("/sys/bus/usb/devices")
TTY_SYSFS = Path("/sys/class/tty")
HIDRAW_SYSFS = Path("/sys/class/hidraw")
WRITER_WAIT_SECONDS = 60

# Only this fixed rule and udev reload run with administrator privileges.
INSTALL_WRITER_ACCESS = """
set -eu
rule=/etc/udev/rules.d/70-stc-usb-writer.rules
if [ ! -e "$rule" ] && [ ! -L "$rule" ]; then
    tmp=$(/usr/bin/mktemp /etc/udev/rules.d/.stc-usb-writer.XXXXXX)
    trap '/usr/bin/rm -f -- "$tmp"' EXIT
    /usr/bin/cat > "$tmp" <<'RULES'
SUBSYSTEM=="usb", ENV{DEVTYPE}=="usb_device", ATTR{idVendor}=="34bf", ATTR{idProduct}=="1001", TAG+="uaccess"
SUBSYSTEM=="hidraw", ATTRS{idVendor}=="34bf", ATTRS{idProduct}=="1001", TAG+="uaccess"
RULES
    /usr/bin/chmod 0644 "$tmp"
    /usr/bin/ln -T -- "$tmp" "$rule" || [ -f "$rule" ]
fi
/usr/bin/udevadm control --reload-rules
/usr/bin/udevadm trigger --action=add --settle --subsystem-match=usb --attr-match=idVendor=34bf --attr-match=idProduct=1001
for device in /sys/bus/usb/devices/*; do
    if [ -r "$device/idVendor" ] && [ "$(/usr/bin/cat "$device/idVendor")" = 34bf ] &&
       [ "$(/usr/bin/cat "$device/idProduct")" = 1001 ]; then
        /usr/bin/udevadm trigger --action=add --settle --subsystem-match=hidraw --parent-match="$device"
    fi
done
"""


def load_image(path):
    """Load the linear Intel HEX records into the upper 64 KiB code bank."""
    code = bytearray(b"\xff" * (CODE_LIMIT - CODE_BASE))
    written = set()
    base = 0
    eof = False
    for lineno, line in enumerate(path.read_text(encoding="ascii").splitlines(), 1):
        line = line.strip()
        if not line:
            continue
        if eof or not line.startswith(":"):
            raise ValueError(f"HEX 第 {lineno} 行格式错误")
        record = bytes.fromhex(line[1:])
        if len(record) < 5 or len(record) != record[0] + 5 or sum(record) & 0xFF:
            raise ValueError(f"HEX 第 {lineno} 行长度或校验错误")
        address = int.from_bytes(record[1:3], "big")
        kind = record[3]
        data = record[4:-1]
        if kind == 0:
            start = base + address
            end = start + len(data)
            if not data or start < CODE_BASE or end > CODE_LIMIT:
                raise ValueError(f"HEX 第 {lineno} 行超出代码区 0xFF0000–0xFFFFFF")
            offset = start - CODE_BASE
            for index, byte in enumerate(data, offset):
                if index in written and code[index] != byte:
                    raise ValueError(f"HEX 第 {lineno} 行包含冲突地址")
                code[index] = byte
                written.add(index)
        elif kind == 1 and address == 0 and not data:
            eof = True
        elif kind == 4 and address == 0 and len(data) == 2:
            base = int.from_bytes(data, "big") << 16
        elif kind == 5 and address == 0 and len(data) == 4:
            continue
        else:
            raise ValueError(f"HEX 第 {lineno} 行记录类型 {kind:02X} 不受支持")
    if not eof or 0 not in written or all(byte == 0xFF for byte in code[:3]):
        raise ValueError("HEX 缺少 EOF 或 0xFF0000 复位入口")
    return bytes(code[:max(written) + 1])


def make_packet(payload):
    body = b"\x6a" + (len(payload) + 6).to_bytes(2, "big") + payload
    frame = b"\x46\xb9" + body + (sum(body) & 0xFFFF).to_bytes(2, "big") + b"\x16"
    return b"\x00" + frame.ljust((len(frame) + REPORT_SIZE - 1) // REPORT_SIZE * REPORT_SIZE, b"\x00")


def read_packet(report):
    if len(report) < 9 or report[:3] != b"\x46\xb9\x68":
        raise ValueError("未收到有效的 STC HID 响应")
    length = int.from_bytes(report[3:5], "big")
    if length < 7 or length + 2 > len(report) or report[length + 1] != 0x16:
        raise ValueError("STC HID 响应长度或帧尾错误")
    expected = int.from_bytes(report[length - 1:length + 1], "big")
    if sum(report[2:length - 1]) & 0xFFFF != expected:
        raise ValueError("STC HID 响应校验错误")
    return report[5:length - 1]


def read_usb_id(device):
    try:
        return int((device / "idVendor").read_text(), 16), int((device / "idProduct").read_text(), 16)
    except (OSError, ValueError):
        return None


def usb_parent(sysfs_path):
    try:
        path = sysfs_path.resolve(strict=True)
    except OSError:
        return None
    return next((parent for parent in path.parents if read_usb_id(parent) is not None), None)


def hid_usb_device(path):
    """Resolve a HIDAPI path to its physical USB port in sysfs."""
    if re.fullmatch(r"/dev/hidraw[0-9]+", path):
        return usb_parent(HIDRAW_SYSFS / Path(path).name / "device")
    interface = re.fullmatch(r"([0-9]+-[0-9]+(?:\.[0-9]+)*):[0-9]+\.[0-9]+", path)
    if interface:
        return (USB_SYSFS / interface[1]).resolve()
    return None


def usb_writer_node(path):
    """Resolve the device node for a hidraw or Linux libusb HID path."""
    if re.fullmatch(r"/dev/hidraw[0-9]+", path):
        return Path(path)
    device = hid_usb_device(path)
    if device is None or read_usb_id(device) != USB_ID:
        return None
    try:
        bus = int((device / "busnum").read_text())
        address = int((device / "devnum").read_text())
    except (OSError, ValueError):
        return None
    return Path(f"/dev/bus/usb/{bus:03d}/{address:03d}")


def usb_writer_address(path):
    device = hid_usb_device(path)
    if device is None:
        return None
    try:
        return int((device / "devnum").read_text())
    except (OSError, ValueError):
        return None


def install_usb_writer_access():
    command = ["/bin/sh", "-c", INSTALL_WRITER_ACCESS]
    if sys.stdin and sys.stdin.isatty() and shutil.which("sudo"):
        command.insert(0, "sudo")
    elif shutil.which("pkexec"):
        command.insert(0, "pkexec")
    else:
        raise ValueError("需要管理员授权。请在有 sudo 的终端或有 pkexec 的桌面会话中运行")
    print("正在申请 STC USB HID 下载权限，请完成系统管理员授权…", flush=True)
    try:
        subprocess.run(command, check=True)
    except subprocess.CalledProcessError as exc:
        raise ValueError("未能安装或应用 STC 下载器权限规则，请完成管理员授权后重试") from exc


def irc_options(info):
    """Build the STC32G12K128 7.4U option payload for the factory 24 MHz preset."""
    # STC-ISP v6.96S selects the trim from byte 26 of the HID identification
    # reply and pairs it with band 0x20 and divider 1 for 24 MHz.
    if len(info) < 27 or info[17:19] != b"\x74U" or info[26] in (0x00, 0xFF):
        raise ValueError("无法读取受支持的 24 MHz 出厂校准值，请用 AiCube-ISP 设置后再烧录")

    options = bytearray(b"\xff" * 40)
    options[3] = options[6] = options[22] = 0
    options[24:28] = IRC_HZ.to_bytes(4, "big")
    options[28:31] = bytes((info[26], 0x20, 1))
    # Copy the reported option registers, including the EEPROM split.
    options[32] = info[9]
    options[35:40] = info[12:17]
    return b"\x04\x00\x00" + CONTROL_KEY + options


def hid_module():
    try:
        import hid
    except ImportError as exc:
        raise ValueError(
            "USB ISP 缺少 HID 支持。请使用 ONE-G-STC-Upgrade，或在当前 Python 环境运行 "
            "python3 -m pip install hidapi pyserial。Ubuntu 系统 Python 可用 "
            "sudo apt install python3-hid python3-serial 后改用 /usr/bin/python3。"
        ) from exc
    if not callable(getattr(hid, "enumerate", None)) or not callable(getattr(hid, "device", None)):
        raise ValueError("当前 hid 模块不兼容，请使用 ONE-G-STC-Upgrade 或安装 pip 包 hidapi")
    return hid


def serial_module():
    try:
        import serial
    except ImportError as exc:
        raise ValueError("缺少 PySerial。请使用 ONE-G-STC-Upgrade 或运行 python3 -m pip install pyserial") from exc
    if not callable(getattr(serial, "Serial", None)):
        raise ValueError("当前 serial 模块不兼容，请使用 ONE-G-STC-Upgrade 或安装 pip 包 pyserial")
    return serial


def writer_location(path):
    if os.name == "nt":
        from windows_usb import usb_location
        return usb_location(path, USB_ID)
    return hid_usb_device(path)


class UsbIsp:
    def __init__(self, path=None, *, port=None, wait_timeout=0, previous_writer=None):
        hid = hid_module()
        devices = (cdc_writer_devices(port, hid) if port else
                   wait_for_usb_writers(hid, path, wait_timeout, previous_writer=previous_writer))
        paths = {os.fsdecode(device["path"]): device["path"] for device in devices}
        if path is None:
            if not paths:
                raise ValueError("未找到 USB Writer。按住 SW1 给板子重新上电，再松开 SW1")
            if len(paths) > 1:
                raise ValueError("有多个 USB Writer，使用 --path 选择：" + ", ".join(sorted(paths)))
            path = next(iter(paths))
        if path not in paths:
            raise ValueError(f"{path} 不是枚举到的 STC USB Writer")
        self.path = path
        if os.name == "nt":
            from windows_usb import writer_report_size
            self.report_size = writer_report_size(path)
        self.handle = hid.device()
        try:
            self.handle.open_path(paths[path])
        except OSError as exc:
            node = usb_writer_node(path)
            if node is None or not node.exists() or os.access(node, os.R_OK | os.W_OK):
                raise ValueError(f"无法打开 {path}，请确认下载器仍连接且未被其他工具占用：{exc}") from exc
            install_usb_writer_access()
            try:
                self.handle.open_path(paths[path])
            except OSError as retry_error:
                raise ValueError(f"已应用权限规则，但仍无法打开 {path}。请重新插入 USB Writer 后重试：{retry_error}") from retry_error

    def __enter__(self):
        return self

    def __exit__(self, *_):
        self.handle.close()

    def send(self, payload):
        frame = make_packet(payload)
        if os.name == "nt":
            from windows_usb import write_reports
            return write_reports(self.handle, frame, self.report_size)
        if self.handle.write(frame) != len(frame):
            raise ValueError("HID 发送不完整")

    def exchange(self, payload, expected=None, timeout=1800):
        self.send(payload)
        reply = read_packet(bytes(self.handle.read(REPORT_SIZE, timeout)))
        if expected is not None and reply[0] not in expected:
            raise ValueError(f"命令 0x{payload[0]:02X} 被拒绝，响应 0x{reply[0]:02X}")
        return reply

    def read_info(self):
        reply = self.exchange(b"\x00\x00")
        if len(reply) < 23:
            raise ValueError("芯片识别响应太短")
        chip = int.from_bytes(reply[20:22], "big")
        if chip != DEVICE_ID:
            raise ValueError(f"目标芯片 ID 为 0x{chip:04X}，工具仅支持 STC32G12K128 (0x{DEVICE_ID:04X})")
        clock = int.from_bytes(reply[1:5], "big")
        version = f"{reply[17] >> 4}.{reply[17] & 15}.{reply[22] & 15}{chr(reply[18])}"
        label = "未设定" if clock in (0, 0xFFFFFFFF) else f"{clock / 1_000_000:.3f} MHz"
        print(f"STC32G12K128，ISP {version}，IRC {label}", flush=True)
        return reply

    def probe(self):
        return int.from_bytes(self.read_info()[1:5], "big")

    def flash(self, code, progress=None):
        info = self.read_info()
        clock = int.from_bytes(info[1:5], "big")
        options = None
        if not 23_520_000 <= clock <= 24_480_000:
            options = irc_options(info)
            print("本次下载将写入芯片的 24 MHz IRC 出厂预置值。", flush=True)
        self.exchange(b"\x01\x00\x00\x00\x00\x00\x00\x80\x00", (0x01,))
        self.exchange(b"\x05\x00\x00" + CONTROL_KEY, (0x05,))
        print("擦除程序区…", flush=True)
        self.exchange(b"\x03\x00\x00" + CONTROL_KEY, (0x03,), timeout=12000)
        for offset in range(0, len(code), FLASH_BLOCK_SIZE):
            block = code[offset:offset + FLASH_BLOCK_SIZE].ljust(FLASH_BLOCK_SIZE, b"\xff")
            header = (b"\x22" if offset == 0 else b"\x02") + offset.to_bytes(2, "big")
            try:
                reply = self.exchange(header + CONTROL_KEY + block)
                if len(reply) < 2 or reply[:2] != b"\x02\x54":
                    raise ValueError(f"写入应答错误：{reply.hex(' ')}")
            except (OSError, ValueError) as exc:
                raise ValueError(f"写入 0x{CODE_BASE + offset:06X} 失败：{exc}") from exc
            if progress:
                progress(min(len(code), offset + FLASH_BLOCK_SIZE), len(code))
        if options is not None:
            print("设置 24 MHz IRC…", flush=True)
            reply = self.exchange(options)
            if reply != b"\x04\x54":
                raise ValueError(f"24 MHz IRC 写入应答错误：{reply.hex(' ')}")
        reply = self.exchange(b"\x07\x00\x00" + CONTROL_KEY)
        if len(reply) < 2 or reply[:2] != b"\x07\x54":
            raise ValueError(f"写入完成应答错误：{reply.hex(' ')}")
        self.send(b"\xff")
        print(f"收到写入完成应答，已发送复位命令（{len(code)} 字节）；请确认应用已启动")


def wait_for_usb_writers(hid, path, timeout, *, previous_writer=None):
    deadline = None if timeout is None else time.monotonic() + timeout
    announced = False
    while True:
        devices = hid.enumerate(*USB_ID)
        paths = {os.fsdecode(device["path"]) for device in devices}
        if previous_writer is not None:
            previous_path, previous_address = previous_writer
            if previous_path not in paths:
                previous_writer = None
            elif previous_address is not None:
                # The same HID path can be reused after a quick USB reconnect.
                address = usb_writer_address(previous_path)
                if address is not None and address != previous_address:
                    previous_writer = None
        if previous_writer is None and paths and (path is None or path in paths):
            return devices
        remaining = None if deadline is None else deadline - time.monotonic()
        if remaining is not None and remaining <= 0:
            if timeout:
                target = f"USB Writer {path}" if path is not None else "USB Writer"
                raise ValueError(f"等待 {target} 超时（{timeout} 秒）")
            return devices if previous_writer is None else []
        if not announced:
            print("等待 USB Writer… 请按住 SW1 给板子重新上电，识别后松开 SW1。按 Ctrl+C 取消。", flush=True)
            announced = True
        time.sleep(0.1 if remaining is None else min(0.1, remaining))


def flash_loop(code, path, wait_timeout):
    completed = failed = 0
    previous_writer = None
    print("循环烧录已启动。每轮完成后更换下一块板，按 Ctrl+C 结束。", flush=True)
    try:
        while True:
            with UsbIsp(path, wait_timeout=wait_timeout, previous_writer=previous_writer) as isp:
                previous_writer = (isp.path, usb_writer_address(isp.path))
                try:
                    isp.flash(code)
                except (OSError, ValueError) as exc:
                    failed += 1
                    print(f"本轮烧录失败（{isp.path}）：{exc}。请拔下此板后继续。",
                          file=sys.stderr, flush=True)
                else:
                    completed += 1
                    print(f"已完成 {completed} 次写入，请更换下一块板。", flush=True)
    finally:
        print(f"循环烧录结束，写入完成 {completed} 次，失败 {failed} 次。", flush=True)


def identify_code(code):
    match = re.search(rb'"app":"ONE-G-STC32G12K128","build":"([a-zA-Z0-9._-]{1,32})"', code)
    return match[1].decode() if match else ""


def cdc_ports():
    if os.name == "nt":
        from windows_usb import cdc_ports as windows_ports
        return windows_ports(CDC_USB_ID)
    result = {}
    for tty in TTY_SYSFS.glob("ttyACM[0-9]*"):
        parent = usb_parent(tty / "device")
        if parent is not None and read_usb_id(parent) == CDC_USB_ID:
            result["/dev/" + tty.name] = parent
    return result


class VersionUnsupported(ValueError):
    """A matching CDC response explicitly rejected the read-only version command."""


def query_application(port):
    serial = serial_module()
    request_id = time.monotonic_ns() % 65536
    with serial.Serial(port, 115200, timeout=0.35, write_timeout=1, exclusive=True) as device:
        device.reset_input_buffer()
        device.write((json.dumps({"id": request_id, "cmd": "info"}) + "\n").encode("ascii"))
        for _ in range(8):
            try:
                reply = json.loads(device.read_until(b"\n", 128))
            except (ValueError, UnicodeError):
                return ""
            if not isinstance(reply, dict) or "id" in reply or reply.get("event") != "io":
                break
    if not isinstance(reply, dict) or type(reply.get("id")) is not int or reply["id"] != request_id:
        return ""
    if reply.get("ok") is False and reply.get("error") == "unknown_command":
        raise VersionUnsupported(f"{port} 已应答，但当前程序不支持 info（unknown_command），无法读取运行版本。")
    if (reply.get("ok") is True and reply.get("app") == APP and isinstance(reply.get("build"), str)
            and re.fullmatch(r"[a-zA-Z0-9._-]{1,32}", reply["build"])):
        return reply["build"]
    return ""


def check_restart(location, expected, timeout=12, *, ports=None, identify=None):
    if not location:
        return False, "无 USB 位置，无法确认应用。请刷新后读取设备"
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        time.sleep(0.35)
        try:
            devices = (ports or cdc_ports)()
            matches = [port for port, path in devices.items() if path == location]
            if len(matches) != 1:
                continue
            build = (identify or query_application)(matches[0])
        except VersionUnsupported as exc:
            return False, str(exc)
        except OSError:
            continue
        if build:
            if not expected:
                return False, f"{matches[0]} 正在运行 {build}，所选文件没有可比对的版本标识"
            if build != expected:
                return False, f"运行版本为 {build}，与预期 {expected} 不符"
            return True, f"{matches[0]} 已重启并确认应用版本 {build}"
    return False, "应用未确认。请检查 USB 连接并重新读取版本。若使用过 SW1，请确认按键已松开"


def cdc_isp(port):
    serial = serial_module()
    with serial.Serial(port, 115200, write_timeout=1, exclusive=True) as device:
        if device.write(b"@STCISP#") != 8:
            raise ValueError("CDC 复位命令发送不完整")
        # The board can disconnect as soon as it receives the command.
        time.sleep(0.1)
    print("已发送 @STCISP#，等待 USB Writer 枚举")


def cdc_writer_devices(port, hid, timeout=8):
    if os.name == "nt":
        from windows_usb import wait_for_writer
        return wait_for_writer(port, hid, timeout)
    tty = Path(port).resolve().name
    target = usb_parent(TTY_SYSFS / tty / "device")
    if not re.fullmatch(r"ttyACM[0-9]+", tty) or target is None or read_usb_id(target) != CDC_USB_ID:
        raise ValueError(f"{port} 不是 STC CDC 下载入口（USB 34bf:ff02）")

    cdc_isp(port)
    deadline = time.monotonic() + timeout
    while True:
        devices = [
            device for device in hid.enumerate(*USB_ID)
            if hid_usb_device(os.fsdecode(device["path"])) == target
        ]
        if devices:
            return devices
        if time.monotonic() >= deadline:
            raise ValueError(f"{port} 发送 ISP 命令后，同一 USB 端口未出现 USB Writer。请用 SW1 进入下载模式")
        time.sleep(0.1)


def add_usb_target_options(command):
    target = command.add_mutually_exclusive_group()
    target.add_argument("--path", help="指定 HID 路径，例如 /dev/hidraw0 或 3-9:1.0")
    target.add_argument("--port", help="通过 STC CDC 虚拟串口进入下载模式，例如 /dev/ttyACM0")


def nonnegative_seconds(value):
    seconds = int(value)
    if seconds < 0:
        raise argparse.ArgumentTypeError("等待时间必须为非负整数")
    return seconds


def main(*, bundled_image=None):
    image = bundled_image or DEFAULT_HEX
    parser = argparse.ArgumentParser(description=(
        "ONE-G STC32G12K128 升级器。不带参数打开窗口，--check 离线自检，--list 列出设备。"
        "烧录命令默认使用内置固件，仅在明确指定 flash 或 flash-cdc 时写入。"
        if bundled_image else __doc__))
    commands = parser.add_subparsers(dest="command", required=True)
    if not bundled_image:
        compiler = commands.add_parser("build", help="用 SDCC MCS-251 编译舵机板")
        compiler.add_argument("--sdcc", default=os.environ.get(
            "SDCC", os.fspath(LOCAL_SDCC) if LOCAL_SDCC.is_file() else "sdcc",
        ))
        compiler.add_argument("-o", "--output", type=Path, default=DEFAULT_HEX)
        boot = commands.add_parser("boot", help="从正在运行的 CDC 切换到 USB Writer")
        boot.add_argument("port", help="例如 /dev/ttyACM0")
    status = commands.add_parser("status", help="通过 STC CDC 只读查询运行版本，不会进入 ISP")
    status.add_argument("--port", help="默认自动选择唯一的 STC 虚拟串口")
    probe = commands.add_parser("probe", help="读取 USB Writer 芯片型号及 IRC，指定 --port 会进入 ISP")
    add_usb_target_options(probe)
    flash = commands.add_parser("flash", help="通过 USB Writer 擦除程序区、写入 HEX")
    flash.add_argument("image", type=Path, nargs="?", default=image)
    flash.add_argument("--loop", action="store_true", help="烧完一块后等待下一块，按 Ctrl+C 结束")
    flash.add_argument("--wait-timeout", type=nonnegative_seconds,
                       help="等待 USB Writer 的秒数（单次默认 60，循环默认持续等待，0 表示立即检查）")
    add_usb_target_options(flash)
    flash_cdc = commands.add_parser("flash-cdc", help="通过 CDC 进入 USB ISP 并写入 HEX")
    flash_cdc.add_argument("image", type=Path, nargs="?", default=image)
    flash_cdc.add_argument("--port", default="/dev/ttyACM0", help="CDC 虚拟串口（默认 /dev/ttyACM0）")
    flash_cdc.set_defaults(path=None, wait_timeout=0, loop=False)
    args = parser.parse_args()

    try:
        if args.command == "build":
            build(args.sdcc, args.output, load_image)
        elif args.command == "status":
            devices = cdc_ports()
            port = args.port or (next(iter(devices)) if len(devices) == 1 else None)
            if port not in devices:
                raise ValueError("请用 --port 选择 STC CDC 串口，可用设备 " + (", ".join(devices) or "无"))
            version = query_application(port)
            if not version:
                raise ValueError("未收到 STC 应用版本，请检查串口，旧版可能不支持 info")
            print(f"{port}  {APP}  {version}")
            if version == "20261228-car1":
                print("此版本存在接口模式和灯光写入问题，请升级到 car2 或更新版。")
        elif args.command == "boot":
            cdc_isp(args.port)
        elif args.command == "probe":
            with UsbIsp(args.path, port=args.port) as isp:
                isp.probe()
        elif args.command in ("flash", "flash-cdc"):
            if args.loop and args.port:
                flash.error("--loop 需通过 USB Writer 等待换板，请去掉 --port")
            code = load_image(args.image)
            if args.loop:
                flash_loop(code, args.path, args.wait_timeout)
            else:
                timeout = WRITER_WAIT_SECONDS if args.wait_timeout is None else args.wait_timeout
                expected = identify_code(code)
                if expected:
                    serial_module()  # Fail before erasing if the restart check cannot run.
                with UsbIsp(args.path, port=args.port, wait_timeout=timeout) as isp:
                    location = writer_location(isp.path)
                    isp.flash(code)
                if expected:
                    confirmed, message = check_restart(location, expected)
                    if not confirmed:
                        raise ValueError(f"写入完成，{message}")
                    print(message)
                else:
                    print("HEX 无可比对的 ONE-G 版本标识，应用未确认。")
    except KeyboardInterrupt:
        print("已取消下载操作。", file=sys.stderr)
        sys.exit(130)
    except (OSError, UnicodeError, ValueError, subprocess.CalledProcessError) as exc:
        sys.exit(f"{parser.prog}: {exc}")


if __name__ == "__main__":
    main()
