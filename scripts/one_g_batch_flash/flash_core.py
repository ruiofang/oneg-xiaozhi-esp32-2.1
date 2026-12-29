"""Firmware validation and isolated USB flashing for ONE-G S3CAM V2.1."""

from argparse import Namespace
from contextlib import contextmanager
from dataclasses import dataclass
import hashlib
from io import BytesIO
import json
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
from tempfile import TemporaryDirectory
import threading
import time
from zlib import crc32

USB_SERIAL_JTAG = (0x303A, 0x1001)
ESPTOOL_VERSION = "4.11.0"
PARTITION_ENTRY = struct.Struct("<HBBII16sI")
# ESP-IDF's elf2image embeds the application ELF's SHA-256 at this offset.
APP_ELF_SHA256_OFFSET = 0xB0

# V2.1 uses the 16 MiB V2 partition layout. Never write its NVS sectors.
FLASH_LAYOUT = {
    "bootloader": (0x0, 0x8000, "Bootloader"),
    "partition-table": (0x8000, 0x1000, "分区表"),
    "otadata": (0xD000, 0x2000, "启动槽位"),
    "app": (0x20000, 0x330000, "应用固件"),
    "assets": (0x680000, 0x980000, "资源包"),
}
BUILD_FILES = {
    "bootloader": "bootloader/bootloader.bin",
    "partition-table": "partition_table/partition-table.bin",
    "otadata": "ota_data_initial.bin",
    "app": "xiaozhi.bin",
    "assets": "generated_assets.bin",
}
OTA_APP_OFFSETS = (FLASH_LAYOUT["app"][0], 0x350000)
OTA_SELECT_ENTRY = struct.Struct("<I20sII")
FLASH_SECTOR_SIZE = 0x1000
OTA_IMG_NEW = 0
OTA_IMG_PENDING_VERIFY = 1
OTA_IMG_VALID = 2
OTA_IMG_INVALID = 3
OTA_IMG_ABORTED = 4
OTA_IMG_UNDEFINED = 0xFFFFFFFF


@dataclass(frozen=True)
class Segment:
    offset: int | None
    path: Path
    size: int
    label: str


@dataclass(frozen=True)
class Firmware:
    directory: Path
    segments: tuple[Segment, ...]
    version: str
    sha256: str
    flash_args: tuple[str, ...]
    app_only: bool = False
    app_id: str = ""

    @property
    def source(self):
        return self.segments[0].path if self.app_only else self.directory

    @classmethod
    def load(cls, source):
        source = Path(source).expanduser()
        selected_app = selected_elf = None
        if source.is_dir():
            directory = source.resolve()
        elif source.suffix.lower() in (".bin", ".elf"):
            if not source.is_file():
                raise ValueError(f"找不到固件文件 {source}，请先完成编译。")
            directory = source.parent.resolve()
            if source.suffix.lower() == ".elf":
                selected_elf = source
                selected_app = source.with_suffix(".bin").resolve()
            else:
                selected_app = source.resolve()
        else:
            raise ValueError("请选择应用固件 .bin、.elf 或完整编译目录。")

        manifest_path = directory / "flasher_args.json"
        manifest = None
        standard_build = all((directory / name).is_file() for name in BUILD_FILES.values())
        if selected_elf is None and selected_app is not None and (
            selected_app.name != BUILD_FILES["app"]
            or not (standard_build or manifest_path.is_file())
        ):
            _, capacity, label = FLASH_LAYOUT["app"]
            with selected_app.open("rb") as file:
                data = file.read(capacity + 1)
            if not 0 < len(data) <= capacity:
                raise ValueError("应用固件大小超出 ONE-G V2.1 的 OTA 分区。")
            version = app_version(data)
            validate_image(data, label)
            return cls(
                selected_app.parent, (Segment(None, selected_app, len(data), label),),
                version, hashlib.sha256(data).hexdigest(), (), app_only=True, app_id=app_id(data),
            )

        if manifest_path.is_file():
            manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
            settings = manifest["flash_settings"]
            if manifest["extra_esptool_args"]["chip"] != "esp32s3" or settings["flash_size"] != "16MB":
                raise ValueError("请选择 ESP32-S3 / 16 MB 的 ONE-G V2.1 编译目录。")
            if settings["flash_mode"] not in ("dio", "qio", "dout", "qout"):
                raise ValueError("固件 Flash 模式不支持。")
            if settings["flash_freq"] not in ("20m", "26m", "40m", "80m", "120m"):
                raise ValueError("固件 Flash 频率不支持。")
            flash_files = {int(offset, 0): name for offset, name in manifest["flash_files"].items()}
            if set(flash_files) != {offset for offset, _, _ in FLASH_LAYOUT.values()}:
                raise ValueError("固件地址与 ONE-G V2.1 的 16 MB 分区不匹配。")
        else:
            settings = {"flash_mode": "keep", "flash_freq": "keep", "flash_size": "keep"}
        segments = []
        digest = hashlib.sha256()
        for name, (offset, capacity, label) in FLASH_LAYOUT.items():
            filename = BUILD_FILES[name]
            if manifest is not None:
                entry = manifest[name]
                if int(entry["offset"], 0) != offset or entry["file"] != flash_files[offset]:
                    raise ValueError(f"{label}的地址或文件名不一致。")
                if entry.get("encrypted") not in (False, "false"):
                    raise ValueError(f"{label}需要加密，当前工具仅支持未加密的设备。")
                filename = entry["file"]
            path = (directory / filename).resolve()
            if not path.is_relative_to(directory):
                raise ValueError(f"{label}文件必须位于所选目录内。")
            if name == "app" and selected_app is not None and path != selected_app:
                raise ValueError(f"请选择 {filename} 或对应的 ELF。")
            if not path.is_file():
                raise ValueError(f"完整烧录缺少{label}文件 {filename}，请先完成 idf.py build。")
            data = path.read_bytes()
            if not 0 < len(data) <= capacity:
                raise ValueError(f"{label}大小超出分区范围。")
            digest.update(struct.pack("<II", offset, len(data)))
            digest.update(data)
            segments.append(Segment(offset, path, len(data), label))

            if name == "partition-table":
                validate_partition_table(data)
            if name == "otadata" and data != b"\xff" * capacity:
                raise ValueError("启动槽位文件必须是完整的初始 OTA 数据。")
            if name in ("bootloader", "app"):
                validate_image(data, label)
            if name == "bootloader" and manifest is None and (data[3] >> 4 != 4 or data[2] > 3):
                raise ValueError("Bootloader 的 Flash 参数与 ONE-G V2.1 的 16 MB 配置不匹配。")
            if name == "app":
                version = app_version(data)
                build_id = app_id(data)
                if selected_elf is not None:
                    validate_elf_match(selected_elf, data)
        return cls(directory, tuple(segments), version, digest.hexdigest(), (
            "--flash_mode", settings["flash_mode"], "--flash_freq", settings["flash_freq"],
            "--flash_size", settings["flash_size"],
        ), app_id=build_id)

    def snapshot(self, destination):
        destination = Path(destination)
        manifest = self.directory / "flasher_args.json"
        if not self.app_only and manifest.is_file():
            shutil.copyfile(manifest, destination / manifest.name)
        copy_name = self.source.name
        if self.app_only and self.source.suffix.lower() != ".bin":
            copy_name = "application.bin"
        for segment in self.segments:
            copy = destination / (copy_name if self.app_only else segment.path.relative_to(self.directory))
            copy.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(segment.path, copy)
        staged = Firmware.load(destination / copy_name if self.app_only else destination)
        if (staged.sha256, staged.flash_args) != (self.sha256, self.flash_args):
            raise ValueError("固件在复制时发生变化，请等编译完成后重新选择。")
        return staged


def app_id(data):
    """Read from the validated image, using the same ELF prefix as the firmware page."""
    return data[APP_ELF_SHA256_OFFSET:APP_ELF_SHA256_OFFSET + 4].hex()


def app_version(data):
    if len(data) < 112 or data[0] != 0xE9 or data[32:36] != b"\x32\x54\xcd\xab":
        raise ValueError("应用文件缺少 ESP-IDF 固件标识。")
    if data[80:112].split(b"\0", 1)[0] != b"xiaozhi":
        raise ValueError("应用文件的工程名不是 xiaozhi。")
    return data[48:80].split(b"\0", 1)[0].decode("utf-8")


def validate_elf_match(path, app):
    digest = hashlib.sha256()
    with path.open("rb") as elf:
        magic = elf.read(4)
        if magic != b"\x7fELF":
            raise ValueError(f"{path.name} 缺少 ELF 文件标识。")
        digest.update(magic)
        for chunk in iter(lambda: elf.read(1024 * 1024), b""):
            digest.update(chunk)
    if app[APP_ELF_SHA256_OFFSET:APP_ELF_SHA256_OFFSET + digest.digest_size] != digest.digest():
        raise ValueError("ELF 和应用 BIN 来自不同构建，请重新编译后再选。")


def validate_partition_table(data, *, exact=False):
    partitions = {}
    for index in range(0, len(data) - PARTITION_ENTRY.size + 1, PARTITION_ENTRY.size):
        magic, kind, subtype, address, size, label, flags = PARTITION_ENTRY.unpack_from(data, index)
        if magic != 0x50AA:
            if data[index:index + 16] != b"\xeb\xeb" + b"\xff" * 14 or (
                data[index + 16:index + 32] != hashlib.md5(data[:index]).digest()
            ):
                raise ValueError("分区表 MD5 校验失败。")
            break
        label = label.rstrip(b"\0")
        if label in partitions:
            raise ValueError("分区表含有重复项。")
        partitions[label] = (kind, subtype, address, size, flags)
    else:
        raise ValueError("分区表缺少 MD5 校验记录。")
    expected = {
        b"nvs": (1, 2, 0x9000, 0x4000, 0),
        b"otadata": (1, 0, 0xD000, 0x2000, 0),
        b"ota_0": (0, 0x10, 0x20000, 0x330000, 0),
        b"ota_1": (0, 0x11, 0x350000, 0x330000, 0),
        b"assets": (1, 0x82, 0x680000, 0x980000, 0),
    }
    if any(partitions.get(key) != value for key, value in expected.items()):
        raise ValueError("分区表中的 NVS、OTA 或资源区域与 ONE-G V2.1 不匹配。")
    if exact and partitions != {**expected, b"phy_init": (1, 1, 0xF000, 0x1000, 0)}:
        raise ValueError("设备的分区表与 ONE-G V2.1 不匹配。")


def validate_image(data, label):
    from esptool.bin_image import LoadFirmwareImage
    from esptool.targets.esp32s3 import ESP32S3ROM
    from esptool.util import FatalError

    try:
        image = LoadFirmwareImage("esp32s3", BytesIO(data))
    except (FatalError, struct.error) as error:
        raise ValueError(f"{label}镜像无效：{error}") from error
    if image.chip_id != ESP32S3ROM.IMAGE_CHIP_ID:
        raise ValueError(f"{label}镜像与 ESP32-S3 不匹配。")
    if image.checksum != image.calculate_checksum() or (
        image.append_digest and image.stored_digest != image.calc_digest
    ):
        raise ValueError(f"{label}镜像校验失败。")


@dataclass(frozen=True)
class Device:
    serial: str
    port: str


def scan_devices():
    from serial.tools import list_ports

    devices = {}
    for port in list_ports.comports():
        if (port.vid, port.pid) != USB_SERIAL_JTAG:
            continue
        serial = (port.serial_number or "").replace(":", "").replace("-", "").upper()
        if re.fullmatch(r"[0-9A-F]{12}", serial):
            devices[serial] = Device(serial, port.device)
    return devices


@contextmanager
def connect_usb(device):
    """Recover the handshake before writing, always following the same USB MAC."""
    import esptool
    import serial

    last_error = None
    for attempt in (1, 2):
        current = scan_devices().get(device.serial)
        if attempt == 2:
            print("状态：连接重试")
            # A reset can briefly drop the USB interface or assign a new tty.
            deadline = time.monotonic() + 2
            time.sleep(0.3)
            current = scan_devices().get(device.serial)
            while current is None and time.monotonic() < deadline:
                time.sleep(0.1)
                current = scan_devices().get(device.serial)
        if current is None:
            last_error = "设备已从 USB 断开"
            print(f"连接 {attempt}/2 失败：{last_error}")
            continue

        print("状态：打开串口")
        print(f"连接 {attempt}/2，实际串口 {current.port}")
        with serial.Serial(baudrate=115200, exclusive=True) as link:
            link.port = current.port
            link.dtr = False
            link.rts = False
            try:
                link.open()
                if scan_devices().get(device.serial) != current:
                    raise serial.SerialException("打开时 USB 串口已重新枚举")
                print("状态：探测下载模式")
                # Probe ROM before resetting so a board started with BOOT can
                # connect directly. Drop pending probe data before forcing reset.
                probe = esptool.ESPLoader(link)
                probe.flush_input()
                link.write_timeout = 1
                try:
                    probe.sync()
                except (esptool.FatalError, serial.SerialTimeoutException):
                    link.reset_output_buffer()
                    print("状态：USB 自动复位")
                    connect_mode = "usb_reset"
                else:
                    print("状态：连接下载模式")
                    connect_mode = "no_reset"
                chip = esptool.detect_chip(link, connect_mode=connect_mode, connect_attempts=2)
            except (esptool.FatalError, OSError) as error:
                last_error = "串口写入超时" if isinstance(error, serial.SerialTimeoutException) else str(error).partition("\n")[0]
                print(f"连接 {attempt}/2 失败：{error}")
                continue
            # Exceptions during identity checks or flash writing propagate;
            # this retry loop only covers opening and handshaking.
            yield chip, current.port
            return
    raise ValueError(f"连接下载模式失败，已尝试 2 次（{last_error}）。可按住 BOOT 上电或复位后重试。")


def verify_usb_target(chip, device):
    import esptool

    print("状态：核对芯片")
    if chip.CHIP_NAME != "ESP32-S3" or chip.secure_download_mode:
        raise ValueError("此设备需要 ESP32-S3 的普通下载模式。")
    if bytes(chip.read_mac()).hex().upper() != device.serial:
        raise ValueError("芯片 MAC 与插入时的 USB 序列号不一致。")
    if chip.get_flash_encryption_enabled() or chip.get_secure_boot_enabled():
        raise ValueError("设备已启用 Flash 加密或安全启动，请使用对应的烧录流程。")
    # ROM mode needs the SPI flash attached before querying its ID.
    if not chip.IS_STUB:
        chip.flash_spi_attach(0)
    size = esptool.detect_flash_size(chip)
    if size != "16MB":
        raise ValueError(f"设备 Flash 容量为 {size or '未知'}，需要 16 MB。")


def ota_update_target(otadata):
    """Choose the inactive app slot and the redundant boot selection sector."""
    if len(otadata) != 2 * FLASH_SECTOR_SIZE:
        raise ValueError("启动槽位读取不完整。")
    active = []
    damaged = False
    for sector in range(2):
        offset = sector * FLASH_SECTOR_SIZE
        sequence, _, state, checksum = OTA_SELECT_ENTRY.unpack_from(otadata, offset)
        if sequence == OTA_IMG_UNDEFINED:
            continue
        if not sequence or checksum != crc32(otadata[offset:offset + 4], 0xFFFFFFFF):
            damaged = True
            continue
        # The V2.1 bootloader treats a still-pending image as aborted on reboot.
        if state in (OTA_IMG_PENDING_VERIFY, OTA_IMG_INVALID, OTA_IMG_ABORTED):
            continue
        if state in (OTA_IMG_NEW, OTA_IMG_VALID, OTA_IMG_UNDEFINED):
            active.append((sequence, sector, state))
        else:
            damaged = True
    if active:
        sequence, sector, state = max(active, key=lambda entry: entry[0])
        if state == OTA_IMG_NEW:
            raise ValueError("设备上次更新等待启动验证，请先正常启动一次。")
        next_sequence, next_sector = sequence + 1, 1 - sector
    elif damaged:
        raise ValueError("设备没有有效的 OTA 启动槽位，请先使用完整固件恢复。")
    else:
        next_sequence, next_sector = 2, 0  # With both records erased or inactive, boot falls back to ota_0.
    if next_sequence >= OTA_IMG_UNDEFINED:
        raise ValueError("设备的 OTA 启动序号已耗尽，请使用完整固件。")

    target_slot = (next_sequence - 1) % len(OTA_APP_OFFSETS)
    selector_offset = FLASH_LAYOUT["otadata"][0] + next_sector * FLASH_SECTOR_SIZE
    checksum = crc32(struct.pack("<I", next_sequence), 0xFFFFFFFF)
    record = OTA_SELECT_ENTRY.pack(next_sequence, b"\xff" * 20, OTA_IMG_NEW, checksum)
    return target_slot, selector_offset, record


def write_ota_segment(stub, offset, path):
    import esptool

    with path.open("rb") as file:
        esptool.write_flash(stub, Namespace(
            addr_filename=[(offset, file)], compress=True, no_compress=False,
            no_stub=False, erase_all=False, force=False, encrypt=False, encrypt_files=None,
            ignore_flash_encryption_efuse_setting=False,
            flash_size="16MB", flash_mode="keep", flash_freq="keep",
        ))


def flash_ota_app(chip, segment, baud):
    stub = chip if chip.IS_STUB else chip.run_stub()
    stub.WRITE_FLASH_ATTEMPTS = 1
    try:
        if baud != 115200:
            stub.change_baud(baud)
        stub.flash_set_parameters(16 * 1024 * 1024)
        print("状态：读取设备分区")
        table_offset, table_size, _ = FLASH_LAYOUT["partition-table"]
        validate_partition_table(stub.read_flash(table_offset, table_size), exact=True)
        data_offset, data_size, _ = FLASH_LAYOUT["otadata"]
        slot, selector_offset, record = ota_update_target(stub.read_flash(data_offset, data_size))

        current_header = stub.read_flash(OTA_APP_OFFSETS[1 - slot], 112)
        try:
            app_version(current_header)
        except ValueError as error:
            raise ValueError("设备缺少已安装的 Xiaozhi 应用，请使用完整固件进行首次烧录。") from error

        print(f"目标应用槽 ota_{slot}，地址 {OTA_APP_OFFSETS[slot]:#08x}")
        write_ota_segment(stub, OTA_APP_OFFSETS[slot], segment.path)
        print("状态：更新启动槽位")
        with TemporaryDirectory(prefix="one-g-ota-selection-") as directory:
            path = Path(directory) / "ota-selection.bin"
            path.write_bytes(record)
            write_ota_segment(stub, selector_offset, path)
    except Exception:
        try:
            stub.watchdog_reset()
        except Exception as error:
            print(f"设备复位未完成：{error}")
        raise
    stub.watchdog_reset()


def flash_usb(firmware, device, baud):
    """Run in a separate process. Check the chip and write on the same open port."""
    import esptool

    if esptool.__version__ != ESPTOOL_VERSION:
        raise ValueError(f"请使用 esptool {ESPTOOL_VERSION}。")
    with connect_usb(device) as (chip, port):
        verify_usb_target(chip, device)
        if firmware.app_only:
            flash_ota_app(chip, firmware.segments[0], baud)
            return

        # esptool 4.11 normally reopens the tty on disconnect. The same tty name
        # may already belong to the next board, so keep this job on its open handle.
        esptool.ESPLoader.WRITE_FLASH_ATTEMPTS = 1
        image_args = [
            value for segment in firmware.segments
            for value in (hex(segment.offset), str(segment.path))
        ]
        esptool.main([
            "--chip", "esp32s3", "--port", port, "--baud", str(baud),
            "--after", "watchdog_reset", "write_flash", *firmware.flash_args, *image_args,
        ], esp=chip)


def run_flash(firmware, device, baud, logfile, report, timeout_s=480):
    """Run one flash job, forwarding progress and keeping the detailed esptool log."""
    python = Path(sys.executable)
    creationflags = 0
    if sys.platform == "win32":
        # Use the console interpreter for redirected output without opening a console window.
        if python.name.lower() == "pythonw.exe":
            python = python.with_name("python.exe")
        creationflags = subprocess.CREATE_NO_WINDOW
    if getattr(sys, "frozen", False) and sys.platform == "linux":
        command = [str(python), "--flash-worker"]
    else:
        command = [str(python), "-X", "utf8", "-u", str(Path(__file__).resolve())]
    command.extend([str(firmware.source), device.serial, device.port, str(baud)])
    verified = 0
    done_bytes = 0
    total = sum(segment.size for segment in firmware.segments)
    expected_checks = len(firmware.segments) + int(firmware.app_only)
    timed_out = threading.Event()
    error = ""
    with logfile.open("w", encoding="utf-8") as log:
        print(f"{device.port} / {device.serial} / {firmware.version} / {firmware.sha256}", file=log)
        with subprocess.Popen(
            command, cwd=firmware.directory, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
            encoding="utf-8", errors="replace", creationflags=creationflags,
        ) as process:
            def expire():
                if process.poll() is None:
                    timed_out.set()
                    process.kill()

            timer = threading.Timer(timeout_s, expire)
            timer.daemon = True
            timer.start()
            try:
                for line in process.stdout:
                    log.write(line)
                    log.flush()
                    if line.startswith("错误："):
                        error = line.removeprefix("错误：").strip()
                    if line.startswith("状态："):
                        report(line.removeprefix("状态：").strip(), 0)
                        continue
                    if line.strip() == "Hash of data verified." and verified < expected_checks:
                        if verified < len(firmware.segments):
                            done_bytes += firmware.segments[verified].size
                        verified += 1
                        if verified == expected_checks:
                            report("重启设备", 99)
                        continue
                    if verified >= len(firmware.segments):
                        continue
                    segment = firmware.segments[verified]
                    match = re.match(r"Writing at .*\((\d+)\s*%\)", line)
                    if match:
                        percent = (100 * done_bytes + segment.size * int(match[1])) // total
                        report(f"写入{segment.label}", min(99, percent))
                    elif line.startswith("Wrote "):
                        report(f"校验{segment.label}", min(99, 100 * (done_bytes + segment.size) // total))
                result = process.wait()
            finally:
                timer.cancel()
        if timed_out.is_set():
            error = "烧录超时，请检查数据线和 USB 集线器后重试。"
        elif result != 0:
            error = error or f"烧录失败（退出码 {result}）。"
        elif verified != expected_checks:
            error = f"只有 {verified}/{expected_checks} 段完成校验。"
        if error:
            print(error, file=log)
    return error


def flash_worker(args):
    try:
        source, usb_serial, port, baud_arg = args
        flash_usb(Firmware.load(source), Device(usb_serial, port), int(baud_arg))
    except Exception as exc:
        print(f"错误：{exc}", file=sys.stderr)
        sys.exit(1)


if __name__ == "__main__":
    flash_worker(sys.argv[1:])
