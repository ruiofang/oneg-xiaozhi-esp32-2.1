"""Build standalone ONE-G GIF executables from the same desktop and USB sources."""
import argparse
import hashlib
import os
from pathlib import Path
import shutil
import subprocess
import sys
from tempfile import TemporaryDirectory
from zipfile import ZipFile, ZIP_DEFLATED

from eye_gif_usb import EDITOR
from flash_core import ESPTOOL_VERSION

SOURCE = Path(__file__).resolve().parent
APP = "ONE-G-GIF"


def build_linux(work, output):
    import esptool
    from PyInstaller.archive.readers import CArchiveReader

    if esptool.__version__ != ESPTOOL_VERSION:
        raise ValueError("需要 esptool " + ESPTOOL_VERSION)
    subprocess.run([
        sys.executable, "-m", "PyInstaller", "--noconfirm", "--onefile", "--windowed",
        "--noupx", "--name", APP, "--collect-data", "esptool", "--collect-submodules", "esptool.targets",
        "--exclude-module", "PyQt5", "--exclude-module", "tkinter", "--exclude-module", "numpy",
        "--exclude-module", "matplotlib", "--add-data", f"{EDITOR}:.", str(SOURCE/"eye_gif_desktop.py"),
    ], cwd=work, check=True, env={**os.environ, "PYINSTALLER_CONFIG_DIR": str(work/"pyi-cache")})
    exe = work/"dist"/APP
    archive = CArchiveReader(str(exe))
    if archive.extract(EDITOR.name) != EDITOR.read_bytes() or not all(
        any(name.endswith(component) for name in archive.toc)
        for component in ("QtWebEngineProcess", "stub_flasher/1/esp32s3.json")
    ):
        raise ValueError("Linux 编辑器或运行库不完整")
    result = subprocess.run([exe, "--check"], capture_output=True, check=True, text=True, cwd=work,
                            env={k: v for k, v in os.environ.items() if not k.startswith("PYTHON")})
    if hashlib.sha256(EDITOR.read_bytes()).hexdigest() not in result.stdout:
        raise ValueError("编辑器校验失败")
    output.mkdir(parents=True, exist_ok=True)
    shutil.copy2(exe, output / APP)


def build_windows(work, output, runtime):
    # Reuse the verified Windows x64 embedded CPython and Qt WebEngine distribution.
    portable = work / "portable.zip"
    if runtime.is_file():
        shutil.copyfile(runtime, portable)
    elif runtime.is_dir():
        with ZipFile(portable, "w", ZIP_DEFLATED, compresslevel=5) as z:
            for f in sorted(runtime.rglob("*")):
                if f.is_file() and not f.is_symlink() and "__pycache__" not in f.parts:
                    z.write(f, f"{APP}/runtime/{f.relative_to(runtime).as_posix()}")
    else:
        raise ValueError("请指定旧版 Windows 的 runtime 目录或仅包含运行库的 ZIP")
    with ZipFile(portable, "a", ZIP_DEFLATED) as z:
        root = APP + "/runtime/"
        lib = root + "Lib/site-packages/"
        if any(not n.startswith(root) or ".." in Path(n).parts for n in z.namelist()):
            raise ValueError("运行库文件路径无效")
        for name in [root+"pythonw.exe", lib+"PySide6/QtWebEngineProcess.exe",
                     lib+"esptool/targets/stub_flasher/1/esp32s3.json",
                     lib+f"esptool-{ESPTOOL_VERSION}.dist-info/METADATA", lib+"serial/__init__.py"]:
            z.getinfo(name)
        for file in [EDITOR, SOURCE/"eye_gif_desktop.py", SOURCE/"eye_gif_usb.py", SOURCE/"flash_core.py"]:
            z.write(file, APP + "/app/" + file.name)
    sources = ["eye_gif_windows.go", "standalone_windows.go"]
    for name in sources:
        shutil.copyfile(SOURCE/name, work/name)
    subprocess.run(["go", "build", "-trimpath", "-ldflags=-H windowsgui -s -w",
                    "-o", APP + ".exe", *sources], cwd=work, check=True,
                   env={**os.environ, "GOOS":"windows", "GOARCH":"amd64", "CGO_ENABLED":"0",
                        "GOTOOLCHAIN":"local", "GOCACHE":str(work/"go-cache")})
    output.mkdir(parents=True, exist_ok=True)
    shutil.copy2(work/(APP + ".exe"), output/(APP + ".exe"))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("stage", type=Path)
    parser.add_argument("--windows-runtime", type=Path, help="Build Windows x64 instead of Linux")
    args = parser.parse_args()
    with TemporaryDirectory(prefix="one-g-gif-") as folder:
        if args.windows_runtime:
            build_windows(Path(folder), args.stage/"Windows-x64"/APP, args.windows_runtime)
        else:
            build_linux(Path(folder), args.stage/"Linux-x86_64"/APP)


if __name__ == "__main__":
    main()
