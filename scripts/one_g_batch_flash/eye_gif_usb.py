#!/usr/bin/env python3
"""Serve the offline GIF editor with an optional local ESP32-S3 USB writer."""
import argparse
from dataclasses import dataclass
import hashlib
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import re
import struct
from tempfile import TemporaryDirectory
from threading import Lock, Thread
from urllib.parse import parse_qs, urlsplit
import webbrowser

from flash_core import (
    ESPTOOL_VERSION, FLASH_LAYOUT, connect_usb, scan_devices,
    validate_partition_table, verify_usb_target,
)

TOOL_DIR = Path(__file__).resolve().parent
EDITOR = TOOL_DIR / "eye_gif_studio.html"
if not EDITOR.is_file():
    EDITOR = TOOL_DIR.parent.parent / "docs/ONE-G/tools/eye_gif_studio.html"

ASSETS_OFFSET, ASSETS_CAPACITY, _ = FLASH_LAYOUT["assets"]
TABLE_OFFSET, TABLE_CAPACITY, _ = FLASH_LAYOUT["partition-table"]
HEADER = struct.Struct("<III")
ENTRY = struct.Struct("<32sIIHH")
GIF_SIZE = 160
FLASH_BAUD = 460800
DEFAULT_BACKUP_DIR = Path.home() / ".local/state/one-g-eye-gif/backups"


@dataclass(frozen=True)
class Asset:
    name: bytes
    data: bytes
    width: int
    height: int


def unpack_assets(image):
    if len(image) < HEADER.size:
        raise ValueError("资源包缺少文件头。")
    count, checksum, size = HEADER.unpack_from(image)
    table_size = count * ENTRY.size
    if not count or table_size > size or len(image) != HEADER.size + size or len(image) > ASSETS_CAPACITY:
        raise ValueError("设备资源包长度或文件表无效。")
    body = memoryview(image)[HEADER.size:]
    if sum(body) & 0xffff != checksum:
        raise ValueError("原资源包校验失败，可使用本机保存的备份恢复。")
    assets = {}
    spans = []
    for i in range(count):
        field, length, offset, width, height = ENTRY.unpack_from(body, i * ENTRY.size)
        name, separator, _ = field.partition(b"\0")
        begin = table_size + offset
        end = begin + 2 + length
        if not separator or not name or name in assets or end > size or body[begin:begin + 2] != b"ZZ":
            raise ValueError("设备资源包存在无效条目。")
        assets[name] = Asset(name, bytes(body[begin + 2:end]), width, height)
        spans.append((begin, end))
    ordered = sorted(spans)
    if any(left[1] > right[0] for left, right in zip(ordered, ordered[1:])):
        raise ValueError("设备资源条目发生重叠。")
    return assets


def pack_assets(assets):
    table = bytearray()
    payload = bytearray()
    for asset in assets.values():
        table.extend(ENTRY.pack(asset.name, len(asset.data), len(payload), asset.width, asset.height))
        payload.extend(b"ZZ")
        payload.extend(asset.data)
    body = table + payload
    if HEADER.size + len(body) > ASSETS_CAPACITY:
        raise ValueError("更换后的资源包超出 ESP32-S3 assets 分区容量。")
    return HEADER.pack(len(assets), sum(body) & 0xffff, len(body)) + body


def validate_gif(data):
    # Only the editor's normalized GIF format is accepted. Raw uploads go
    # through the browser decoder and encoder before they reach this function.
    if len(data) < 13 or data[:6] != b"GIF89a":
        raise ValueError("请先通过编辑器转换 GIF。")
    if struct.unpack_from("<HH", data, 6) != (GIF_SIZE, GIF_SIZE) or not data[10] & 0x80:
        raise ValueError("设备表情需要带全局调色板的 160×160 GIF。")
    cursor = 13 + 3 * (2 << (data[10] & 7))
    frames = 0

    def skip_blocks(offset):
        while offset < len(data):
            length = data[offset]
            offset += 1
            if not length:
                return offset
            offset += length
        raise ValueError("GIF 数据块不完整。")

    while cursor < len(data):
        tag = data[cursor]
        cursor += 1
        if tag == 0x3b and frames and cursor == len(data):
            return
        if tag == 0x21 and cursor < len(data) and data[cursor] in (0xf9, 0xff):
            label = data[cursor]
            if label == 0xf9 and (cursor + 6 >= len(data) or data[cursor + 1] != 4):
                raise ValueError("GIF 帧控制块无效。")
            cursor = skip_blocks(cursor + 1)
        elif tag == 0x2c and cursor + 10 < len(data):
            x, y, width, height = struct.unpack_from("<HHHH", data, cursor)
            flags, lzw_bits = data[cursor + 8:cursor + 10]
            if not width or not height or x + width > GIF_SIZE or y + height > GIF_SIZE or (
                flags or not 2 <= lzw_bits <= 8
            ):
                raise ValueError("GIF 帧位置或像素格式无效。")
            cursor = skip_blocks(cursor + 10)
            frames += 1
        else:
            break
    raise ValueError("GIF 结构不完整或包含设备不支持的数据块。")


def replace_expression(image, target, gif):
    validate_gif(gif)
    assets = unpack_assets(image)
    name = ("cat_eye_" + target + ".gif").encode("ascii")
    if b"cat_eye_neutral.gif" not in assets or name not in assets:
        raise ValueError("设备中没有对应的猫眼 GIF。请先烧录 V2.1 的 GIF 动态猫眼固件和资源包。")
    previous = assets[name]
    assets[name] = Asset(name, gif, previous.width, previous.height)
    return pack_assets(assets)


def read_assets(stub, report):
    header = stub.read_flash(ASSETS_OFFSET, HEADER.size)
    if len(header) != HEADER.size:
        raise ValueError("资源分区文件头读取不完整。")
    count, _, size = HEADER.unpack(header)
    if not count or count * ENTRY.size > size or size > ASSETS_CAPACITY - HEADER.size:
        raise ValueError("设备资源分区文件头无效，可尝试恢复上一次备份。")
    report("读取现有资源…", 5)

    def progress(done, total):
        report("读取现有资源…", 5 + done * 52 // total)

    body = stub.read_flash(ASSETS_OFFSET + HEADER.size, size, progress)
    return header + body


def save_backup(path, image):
    path.parent.mkdir(parents=True, exist_ok=True)
    with TemporaryDirectory(dir=path.parent) as directory:
        staged = Path(directory) / "backup.bin"
        with staged.open("wb") as file:
            file.write(image)
            file.flush()
            os.fsync(file.fileno())
        staged.replace(path)


def write_assets(stub, image, report):
    import esptool

    with TemporaryDirectory() as directory:
        path = Path(directory) / "assets.bin"
        path.write_bytes(image)
        report("写入资源分区…", 62)
        # Use the v4.11 write operation on the same stub used to read and
        # validate this image. It must not reconnect through a recycled port.
        stub.WRITE_FLASH_ATTEMPTS = 1
        with path.open("rb") as file:
            esptool.write_flash(stub, argparse.Namespace(
                addr_filename=[(ASSETS_OFFSET, file)], compress=True, no_compress=False,
                no_stub=False, erase_all=False, force=False, encrypt=False, encrypt_files=None,
                ignore_flash_encryption_efuse_setting=False,
                flash_size="16MB", flash_mode="keep", flash_freq="keep",
            ))
    report("校验资源分区…", 94)
    if stub.flash_md5sum(ASSETS_OFFSET, len(image)) != hashlib.md5(image).hexdigest():
        raise ValueError("资源分区回读校验失败。")


def flash_expression(device, target, gif, backup_dir, report):
    import esptool

    if esptool.__version__ != ESPTOOL_VERSION:
        raise ValueError(f"请使用 esptool {ESPTOOL_VERSION}。")
    backup = backup_dir / f"{device.serial}.bin"
    recovery = gif is None
    if recovery:
        if not backup.is_file() or backup.stat().st_size > ASSETS_CAPACITY:
            raise ValueError("本机没有这台设备的有效资源备份。")
        image = backup.read_bytes()
        unpack_assets(image)
    report("连接 ESP32-S3 下载模式…", 0)
    reset_failed = False
    with connect_usb(device) as (chip, _):
        verify_usb_target(chip, device)
        stub = chip if chip.IS_STUB else chip.run_stub()
        try:
            stub.change_baud(FLASH_BAUD)
            stub.flash_set_parameters(ASSETS_OFFSET + ASSETS_CAPACITY)
            validate_partition_table(stub.read_flash(TABLE_OFFSET, TABLE_CAPACITY))
            if not recovery:
                original = read_assets(stub, report)
                image = replace_expression(original, target, gif)
                if image == original:
                    return "表情与设备中的文件相同。"
                save_backup(backup, original)
            try:
                write_assets(stub, image, report)
            except Exception as error:
                raise ValueError(f"写入或校验失败。重新连接后可用「恢复上次备份」。{error}") from error
        finally:
            try:
                stub.watchdog_reset()
            except Exception as error:
                reset_failed = True
                print(f"设备复位未完成：{error}", flush=True)
    result = "备份已恢复并校验。" if recovery else "表情已写入并通过校验。"
    return result + "自动重启未确认，请按板上的 RST 键。" if reset_failed else result


def list_usb_devices():
    return [{"serial": device.serial, "port": device.port} for device in scan_devices().values()]


class FlashJobs:
    def __init__(self, backup_dir):
        self.backup_dir = backup_dir
        self.lock = Lock()
        self.job = {"id": 0, "running": False}

    def snapshot(self):
        with self.lock:
            return dict(self.job)

    def update(self, **fields):
        with self.lock:
            self.job.update(fields)

    def start_job(self, serial, target, gif):
        if gif is not None:
            if not re.fullmatch(r"[a-z]{1,18}", target) or not 0 < len(gif) <= ASSETS_CAPACITY:
                raise ValueError("表情目标或文件大小无效。")
            validate_gif(gif)
        device = scan_devices().get(serial)
        if device is None:
            raise ValueError("USB 设备已断开，请刷新设备列表。")
        with self.lock:
            if self.job["running"]:
                raise ValueError("有一项 USB 写入正在运行。")
            job_id = self.job["id"] + 1
            self.job = {"id": job_id, "running": True, "message": "等待 USB…", "percent": 0}
        Thread(target=self.run_job, args=(device, target, gif), daemon=False).start()
        return job_id

    def run_job(self, device, target, gif):
        try:
            message = flash_expression(
                device, target, gif, self.backup_dir,
                lambda message, percent: self.update(message=message, percent=percent),
            )
        except Exception as error:
            self.update(running=False, error=True, message=str(error))
        else:
            self.update(running=False, error=False, message=message, percent=100)


class EditorServer(ThreadingHTTPServer):
    def __init__(self, backup_dir):
        super().__init__(("127.0.0.1", 0), EditorHandler)
        self.origin = f"http://127.0.0.1:{self.server_port}"
        self.jobs = FlashJobs(backup_dir)
        self.page = EDITOR.read_bytes()


class EditorHandler(BaseHTTPRequestHandler):
    def reply(self, data, status=200, mime="application/json; charset=utf-8"):
        if not isinstance(data, bytes):
            data = json.dumps(data, ensure_ascii=False).encode()
        self.send_response(status)
        self.send_header("Content-Type", mime)
        self.send_header("Content-Length", str(len(data)))
        self.send_header("Cache-Control", "no-store")
        self.send_header("X-Content-Type-Options", "nosniff")
        self.send_header("X-Frame-Options", "DENY")
        self.end_headers()
        self.wfile.write(data)

    def allowed_host(self):
        return self.headers.get("Host") == urlsplit(self.server.origin).netloc

    def do_GET(self):
        if not self.allowed_host():
            self.reply({"error": "仅限本地编辑器。"}, 403)
        elif self.path == "/":
            self.reply(self.server.page, mime="text/html; charset=utf-8")
        elif self.path == "/api/devices":
            self.reply(list_usb_devices())
        elif self.path == "/api/status":
            self.reply(self.server.jobs.snapshot())
        else:
            self.reply({"error": "页面不存在。"}, 404)

    def do_POST(self):
        if not self.allowed_host() or self.headers.get("Origin") != self.server.origin:
            self.reply({"error": "仅限本地编辑器。"}, 403)
            return
        url = urlsplit(self.path)
        if url.path not in ("/api/flash", "/api/restore"):
            self.reply({"error": "页面不存在。"}, 404)
            return
        try:
            args = parse_qs(url.query)
            serial = args.get("serial", [""])[0]
            target = args.get("target", [""])[0]
            self.connection.settimeout(10)
            length = int(self.headers.get("Content-Length", "0"))
            gif = None
            if url.path == "/api/flash":
                if not 0 < length <= ASSETS_CAPACITY:
                    raise ValueError("GIF 文件大小无效。")
                gif = self.rfile.read(length)
                if len(gif) != length:
                    raise ValueError("未收到完整的 GIF。")
            elif length != 0:
                raise ValueError("恢复备份不需要上传文件。")
            job_id = self.server.jobs.start_job(serial, target, gif)
        except (ValueError, OSError) as error:
            self.reply({"error": str(error)}, 400)
        else:
            self.reply({"id": job_id}, 202)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--no-browser", action="store_true")
    parser.add_argument("--backup-dir", type=Path, default=DEFAULT_BACKUP_DIR)
    args = parser.parse_args()
    try:
        import esptool
        import serial  # noqa: F401
        if esptool.__version__ != ESPTOOL_VERSION:
            raise ImportError
    except ImportError:
        parser.exit(1, "请先安装 requirements.txt 中的 esptool 和 pyserial。\n")

    with EditorServer(args.backup_dir) as server:
        print(f"猫眼 GIF 编辑器：{server.origin}/", flush=True)
        if not args.no_browser:
            webbrowser.open(server.origin + "/")
        try:
            server.serve_forever()
        except KeyboardInterrupt:
            print("\n关闭本地编辑器。进行中的 USB 操作结束后退出。", flush=True)


if __name__ == "__main__":
    main()
