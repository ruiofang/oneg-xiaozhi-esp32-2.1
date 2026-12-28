"""Build the offline Windows x64 STC upgrader or the separate Qt debugger."""
import argparse
import hashlib
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import zipfile

import stc
from stc_upgrade import identify_code


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
LAUNCHER = ROOT / "scripts" / "one_g_batch_flash"
NAME = "ONE-G-STC-Upgrade"
DEBUGGER = "ONE-G-STC-Debug"
WHEEL = "hidapi-0.16.0-cp313-cp313-win_amd64.whl"
WHEEL_SHA = "085d347725edbadc265db833615ffcddb619f2d702b544e530af3b0df08c770c"
QT_WHEELS = {
    "PyQt5-5.15.11-cp38-abi3-win_amd64.whl": "bdde598a3bb95022131a5c9ea62e0a96bd6fb28932cc1619fd7ba211531b7517",
    "PyQt5_Qt5-5.15.2-py3-none-win_amd64.whl": "750b78e4dba6bdf1607febedc08738e318ea09e9b10aea9ff0d73073f11f6962",
    "pyqt5_sip-12.17.2-cp313-cp313-win_amd64.whl": "7e0d663b583a4d3ac63c9fbade2228de6ee628b44a025f5fd964b97dbbcbebc9",
}


def default_runtime(tools):
    runtime = tools / "ONE-G-USB-Batch-windows-x64.zip"
    archived = tools / "历史备份" / runtime.name
    return archived if not runtime.is_file() and archived.is_file() else runtime


def add_python(out, runtime, name):
    # Reuse the embedded Python 3.13 and pyserial, never the ESP32 flasher or images.
    with zipfile.ZipFile(runtime) as source:
        for member in source.infolist():
            path = member.filename.removeprefix("ONE-G-USB-Batch/")
            if member.is_dir() or not path.startswith("runtime/"):
                continue
            if "/site-packages/" in path and not path.startswith(
                    ("runtime/Lib/site-packages/serial/", "runtime/Lib/site-packages/pyserial-3.5.dist-info/")):
                continue
            if name == DEBUGGER and path.startswith(("runtime/tcl/", "runtime/Lib/tkinter/",
                                                     "runtime/_tkinter", "runtime/tcl86", "runtime/tk86")):
                continue
            out.writestr(name + "/" + path, source.read(member))
    for path in ("python.exe", "python313.dll", "Lib/site-packages/serial/serialwin32.py"):
        out.getinfo(name + "/runtime/" + path)


def prepare_debugger(bundle, runtime, wheels):
    modules = {"__init__.py", "sip.cp313-win_amd64.pyd", "QtCore.pyd", "QtGui.pyd", "QtWidgets.pyd",
               "Qt5/plugins/platforms/qwindows.dll", "Qt5/plugins/styles/qwindowsvistastyle.dll"}
    modules.update("Qt5/bin/" + dll + ".dll" for dll in (
        "Qt5Core", "Qt5Gui", "Qt5Widgets", "msvcp140", "msvcp140_1", "msvcp140_2", "concrt140"))
    pyqt = {"PyQt5/" + name for name in modules}
    packages = DEBUGGER + "/runtime/Lib/site-packages/"
    with zipfile.ZipFile(bundle, "w", compression=zipfile.ZIP_DEFLATED, compresslevel=9) as out:
        add_python(out, runtime, DEBUGGER)
        for filename, sha in QT_WHEELS.items():
            wheel = wheels / filename
            if hashlib.sha256(wheel.read_bytes()).hexdigest() != sha:
                raise ValueError(f"Windows 运行库校验失败 {filename}")
            with zipfile.ZipFile(wheel) as source:
                for path in source.namelist():
                    if path in pyqt or path.endswith((".dist-info/METADATA", "/LICENSE")):
                        out.writestr(packages + path, source.read(path))
        for path in pyqt:
            out.getinfo(packages + path)
        out.write(HERE / "tools/qt5_servo_debugger.py", DEBUGGER + "/qt5_servo_debugger.py")
        out.write(ROOT / "LICENSE", DEBUGGER + "/LICENSE.txt")
        out.write("/usr/share/common-licenses/GPL-3", DEBUGGER + "/PyQt5-GPL-3.txt")


def prepare(bundle, runtime, wheel, firmware):
    if not identify_code(stc.load_image(firmware)):
        raise ValueError("内置 HEX 缺少 ONE-G 应用标识，请先编译扩展板固件")
    if hashlib.sha256(wheel.read_bytes()).hexdigest() != WHEEL_SHA:
        raise ValueError("hidapi Windows x64 wheel 校验失败")
    with zipfile.ZipFile(bundle, "w", compression=zipfile.ZIP_DEFLATED, compresslevel=9) as out:
        add_python(out, runtime, NAME)
        with zipfile.ZipFile(wheel) as source:
            for member in source.infolist():
                if not member.is_dir():
                    out.writestr(NAME + "/runtime/Lib/site-packages/" + member.filename, source.read(member))
        for path in ("stc.py", "native/build.py", "windows_usb.py", "stc_upgrade.py"):
            out.write(HERE / path, NAME + "/" + path)
        out.write(firmware, NAME + "/servo_pwm.hex")
        out.write(ROOT / "LICENSE", NAME + "/LICENSE.txt")
        for path in ("_tkinter.pyd", "tcl/tcl8.6/init.tcl", "Lib/tkinter/__init__.py"):
            out.getinfo(NAME + "/runtime/" + path)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--runtime", type=Path, default=default_runtime(ROOT.parent / "DIY_TOOL"),
                        help="Windows x64 运行包，默认依次查找 DIY_TOOL 和 DIY_TOOL/历史备份")
    parser.add_argument("--wheel", type=Path, default=HERE / "build" / WHEEL)
    parser.add_argument("--hex", type=Path, default=stc.DEFAULT_HEX)
    parser.add_argument("--debugger", action="store_true", help="构建独立的串口调试工具，不包含烧录功能")
    parser.add_argument("--qt-wheels", type=Path, default=HERE / "build/qt-wheels")
    parser.add_argument("--out", type=Path)
    args = parser.parse_args()
    if not args.runtime.is_file():
        parser.error(f"找不到 {args.runtime}，请用 --runtime 指定 ONE-G-USB-Batch-windows-x64.zip")
    app = DEBUGGER if args.debugger else NAME
    script = "qt5_servo_debugger.py" if args.debugger else "stc_upgrade.py"
    title = "ONE-G STC 扩展板调试" if args.debugger else "ONE-G STC 扩展板升级"
    output = (args.out or HERE / "build" / "windows" / (app + ".exe")).resolve()
    output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory() as directory:
        work = Path(directory)
        if args.debugger:
            prepare_debugger(work / "portable.zip", args.runtime, args.qt_wheels)
        else:
            prepare(work / "portable.zip", args.runtime, args.wheel, args.hex)
        sources = ["batch_flash_windows.go", "standalone_windows.go"]
        for name in sources:
            code = (LAUNCHER / name).read_text()
            code = code.replace("ONE-G-USB-Batch", app).replace("batch_flash.py", script)
            code = code.replace("one-g-usb-batch-", "one-g-stc-").replace("ONE-G USB 批量烧录", title)
            (work / name).write_text(code)
        subprocess.run(["go", "build", "-trimpath", "-ldflags=-H windowsgui -s -w", "-o", "stc.exe", *sources],
                       cwd=work, check=True, env={**os.environ, "GOOS": "windows", "GOARCH": "amd64",
                       "CGO_ENABLED": "0", "GOTOOLCHAIN": "local", "GOCACHE": str(HERE / "build" / "go-cache")})
        shutil.copyfile(work / "stc.exe", output)
    print(f"{output}  {output.stat().st_size:,} bytes")


if __name__ == "__main__":
    main()
