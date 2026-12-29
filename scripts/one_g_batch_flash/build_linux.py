"""Make an x86_64 Linux flasher with only the validated firmware and runtime."""
from argparse import ArgumentParser
from pathlib import Path
import os
import platform
import shutil
import subprocess
import sys
from tempfile import TemporaryDirectory

from flash_core import ESPTOOL_VERSION, Firmware


def main():
    parser = ArgumentParser(description=__doc__)
    parser.add_argument("build", type=Path, help="ESP-IDF build directory")
    parser.add_argument("destination", type=Path, help="output directory")
    args = parser.parse_args()
    if sys.platform != "linux" or platform.machine() != "x86_64":
        parser.error("Run on Linux x86_64")
    import esptool
    from PyInstaller.archive.readers import CArchiveReader

    if esptool.__version__ != ESPTOOL_VERSION:
        parser.error(f"Install esptool {ESPTOOL_VERSION} before packaging")
    source = Path(__file__).resolve().parent
    firmware = Firmware.load(args.build)
    if firmware.app_only:
        parser.error("A full firmware directory is required")
    name = "ONE-G-USB-Batch"
    with TemporaryDirectory(prefix="one-g-batch-linux-") as tmp:
        root = Path(tmp)
        folder = root / "firmware"
        folder.mkdir()
        firmware.snapshot(folder)
        subprocess.run([
            sys.executable, "-m", "PyInstaller", "--clean", "--noconfirm",
            "--onefile", "--noupx", "--name", name, "--distpath", str(root / "dist"),
            "--workpath", str(root / "work"), "--specpath", str(root),
            "--collect-data", "esptool", "--collect-submodules", "esptool.targets",
            "--add-data", f"{folder}:build", str(source / "batch_flash.py"),
        ], cwd=root, check=True, env={**os.environ, "PYINSTALLER_CONFIG_DIR": str(root / "cache")})
        exe = root / "dist" / name
        bundle = CArchiveReader(str(exe))
        for file in folder.rglob("*"):
            if file.is_file() and bundle.extract("build/" + file.relative_to(folder).as_posix()) != file.read_bytes():
                raise ValueError(f"Wrong embedded file: {file.name}")
        if "esptool/targets/stub_flasher/1/esp32s3.json" not in bundle.toc:
            raise ValueError("Missing ESP32-S3 flasher stub")
        test = subprocess.run([exe, "--check"], check=True, cwd=root, capture_output=True, text=True,
                              env={k: v for k, v in os.environ.items() if not k.startswith("PYTHON")})
        if firmware.sha256 not in test.stdout or firmware.app_id not in test.stdout:
            raise ValueError("Embedded firmware check failed")
        args.destination.mkdir(exist_ok=True, parents=True)
        shutil.copy2(exe, args.destination / name)
        print(test.stdout, end="")


if __name__ == "__main__":
    main()
