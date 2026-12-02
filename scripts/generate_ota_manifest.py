#!/usr/bin/env python3
"""Prepare a Xiaozhi-compatible static OTA release from build/xiaozhi.bin."""

from __future__ import annotations

import argparse
import hashlib
import json
import shutil
import struct
import sys
from pathlib import Path
from urllib.parse import quote, urljoin


PROJECT_ROOT = Path(__file__).resolve().parent.parent
DEFAULT_FIRMWARE = PROJECT_ROOT / "build" / "xiaozhi.bin"
DEFAULT_OUTPUT_DIR = PROJECT_ROOT / "releases" / "ota"
DEFAULT_BASE_URL = "http://120.27.145.121:8090/xiaozhi/AI_Board_V2.1/CAA/OTA/"

ESP_IMAGE_MAGIC = 0xE9
ESP_APP_DESC_MAGIC = 0xABCD5432
IMAGE_HEADER_SIZE = 24
SEGMENT_HEADER_SIZE = 8
APP_DESC_OFFSET = IMAGE_HEADER_SIZE + SEGMENT_HEADER_SIZE


def _decode_c_string(data: bytes) -> str:
    return data.split(b"\0", 1)[0].decode("utf-8")


def read_app_description(firmware: Path) -> dict[str, str]:
    """Read esp_app_desc_t fields from the first ESP application segment."""
    with firmware.open("rb") as file:
        header = file.read(APP_DESC_OFFSET + 0xB0)

    if len(header) < APP_DESC_OFFSET + 0xB0:
        raise ValueError(f"firmware is too small to contain esp_app_desc_t: {firmware}")
    if header[0] != ESP_IMAGE_MAGIC:
        raise ValueError(f"not an ESP application image (magic != 0xE9): {firmware}")

    app_desc = header[APP_DESC_OFFSET:]
    magic = struct.unpack_from("<I", app_desc, 0)[0]
    if magic != ESP_APP_DESC_MAGIC:
        raise ValueError(
            f"invalid esp_app_desc_t magic 0x{magic:08x}, expected 0x{ESP_APP_DESC_MAGIC:08x}"
        )

    return {
        "version": _decode_c_string(app_desc[0x10:0x30]),
        "project_name": _decode_c_string(app_desc[0x30:0x50]),
        "compile_time": (
            _decode_c_string(app_desc[0x60:0x70])
            + "T"
            + _decode_c_string(app_desc[0x50:0x60])
        ),
        "idf_version": _decode_c_string(app_desc[0x70:0x90]),
        "elf_sha256": app_desc[0x90:0xB0].hex(),
    }


def sha256_file(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as file:
        for chunk in iter(lambda: file.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def prepare_release(
    firmware: Path,
    output_dir: Path,
    base_url: str,
    manifest_name: str,
    firmware_name: str | None,
    force: bool,
) -> tuple[Path, Path, dict[str, object]]:
    firmware = firmware.resolve()
    if not firmware.is_file():
        raise FileNotFoundError(f"firmware not found: {firmware}")

    app = read_app_description(firmware)
    version = app["version"]
    if not version:
        raise ValueError("firmware application version is empty")

    if firmware_name is None:
        firmware_name = f"xiaozhi-v{version}.bin"
    if Path(firmware_name).name != firmware_name:
        raise ValueError("--firmware-name must be a file name, not a path")
    if Path(manifest_name).name != manifest_name:
        raise ValueError("--manifest-name must be a file name, not a path")

    output_dir.mkdir(parents=True, exist_ok=True)
    published_firmware = output_dir / firmware_name
    if firmware != published_firmware.resolve():
        shutil.copy2(firmware, published_firmware)

    normalized_base_url = base_url.rstrip("/") + "/"
    firmware_url = urljoin(normalized_base_url, quote(firmware_name))
    manifest: dict[str, object] = {
        "firmware": {
            "version": version,
            "url": firmware_url,
            "force": 1 if force else 0,
            "size": published_firmware.stat().st_size,
            "sha256": sha256_file(published_firmware),
        },
        "build": {
            "project_name": app["project_name"],
            "compile_time": app["compile_time"],
            "idf_version": app["idf_version"],
            "elf_sha256": app["elf_sha256"],
        },
    }

    manifest_path = output_dir / manifest_name
    temporary_path = manifest_path.with_suffix(manifest_path.suffix + ".tmp")
    temporary_path.write_text(
        json.dumps(manifest, ensure_ascii=False, indent=2) + "\n",
        encoding="utf-8",
    )
    temporary_path.replace(manifest_path)
    return published_firmware, manifest_path, manifest


def parse_args() -> argparse.Namespace:
    parser = argparse.ArgumentParser(
        description=(
            "Copy an ESP-IDF application image and generate a static latest.json "
            "compatible with the project's original OTA response parser."
        )
    )
    parser.add_argument(
        "--firmware",
        type=Path,
        default=DEFAULT_FIRMWARE,
        help=f"application image (default: {DEFAULT_FIRMWARE})",
    )
    parser.add_argument(
        "--output-dir",
        type=Path,
        default=DEFAULT_OUTPUT_DIR,
        help=f"local publishing directory (default: {DEFAULT_OUTPUT_DIR})",
    )
    parser.add_argument(
        "--base-url",
        default=DEFAULT_BASE_URL,
        help=f"public URL corresponding to --output-dir (default: {DEFAULT_BASE_URL})",
    )
    parser.add_argument(
        "--manifest-name",
        default="latest.json",
        help="manifest file name (default: latest.json)",
    )
    parser.add_argument(
        "--firmware-name",
        help="published firmware file name (default: xiaozhi-v<version>.bin)",
    )
    parser.add_argument(
        "--force",
        action="store_true",
        help="set firmware.force to 1 so devices install even when the version is not newer",
    )
    return parser.parse_args()


def main() -> int:
    args = parse_args()
    try:
        firmware, manifest_path, manifest = prepare_release(
            firmware=args.firmware,
            output_dir=args.output_dir.resolve(),
            base_url=args.base_url,
            manifest_name=args.manifest_name,
            firmware_name=args.firmware_name,
            force=args.force,
        )
    except (OSError, UnicodeError, ValueError, struct.error) as error:
        print(f"error: {error}", file=sys.stderr)
        return 1

    firmware_info = manifest["firmware"]
    print(f"Firmware: {firmware}")
    print(f"Manifest: {manifest_path}")
    print(f"Version:  {firmware_info['version']}")
    print(f"URL:      {firmware_info['url']}")
    print(f"SHA-256:  {firmware_info['sha256']}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
