#!/usr/bin/env python3
"""Build and check the offline ONE-G STC updater or debugger on Linux."""

import argparse
import os
from pathlib import Path
import platform
import subprocess
import sys
import tempfile

import stc


HERE = Path(__file__).resolve().parent
NAME = "ONE-G-STC-Upgrade"
DEBUGGER = "ONE-G-STC-Debug"


def build(firmware, output, debugger=False):
    if not sys.platform.startswith("linux") or platform.machine() != "x86_64":
        raise ValueError("本发布包需要在 Linux x86_64 主机上构建")
    from PyInstaller.archive.readers import CArchiveReader
    name = DEBUGGER if debugger else NAME
    output = output.resolve()
    output.mkdir(parents=True, exist_ok=True)
    # Keep the previous executable until the replacement passes all offline checks.
    with tempfile.TemporaryDirectory(prefix=".stc-build-", dir=output) as tmp:
        stage = Path(tmp)
        if debugger:
            import PyQt5.QtWidgets  # fail early if the build dependency is missing
            extra = ["--exclude-module", "tkinter", str(HERE / "tools/qt5_servo_debugger.py")]
            markers = ["Qt OK", "rainbow 30%", "breathe/blink ms"]
        else:
            import stc_upgrade
            image = stage / "servo_pwm.hex"
            image.write_bytes(firmware.read_bytes())
            stc_upgrade.self_check(image)
            markers = [stc.identify_code(stc.load_image(image)), "HID OK"]
            extra = ["--add-data", f"{image}:.", "--exclude-module", "PyQt5", str(HERE / "stc_upgrade.py")]
        subprocess.run([
            sys.executable, "-m", "PyInstaller", "--onefile", "--noupx",
            "--noconfirm", "--log-level", "WARN", "--name", name,
            "--specpath", str(stage), "--workpath", str(stage / "work"),
            "--distpath", str(stage), "--paths", str(HERE),
            "--exclude-module", "windows_usb", "--exclude-module", "numpy", *extra,
        ], cwd=HERE, check=True)
        program = stage / name
        archive = CArchiveReader(str(program))
        if not debugger and archive.extract("servo_pwm.hex") != image.read_bytes():
            raise ValueError("打包后的固件与输入 HEX 不一致")
        if debugger and "servo_pwm.hex" in archive.toc:
            raise ValueError("独立调试器不应包含升级固件")
        check = subprocess.run(
            [program, "--check"], cwd=output, check=True, capture_output=True,
            text=True, env={"PATH": "/nonexistent", "LANG": "C.UTF-8", "HOME": str(stage),
                            "TMPDIR": str(stage), "PYTHONHOME": "/nonexistent"})
        print(check.stdout.strip())
        if not all(marker in check.stdout for marker in markers):
            raise ValueError("独立运行检查失败")
        program.replace(output / name)
    print(output / name)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--firmware", type=Path, default=stc.DEFAULT_HEX)
    mode.add_argument("--debugger", action="store_true", help="构建独立的灯带、舵机和输入调试器")
    parser.add_argument("--output", type=Path, default=HERE / "build" / "linux")
    args = parser.parse_args()
    try:
        build(args.firmware, args.output, args.debugger)
    except subprocess.CalledProcessError as exc:
        sys.exit(exc.stderr or str(exc))
    except (ImportError, OSError, ValueError) as exc:
        sys.exit(str(exc))
