"""Standalone Linux and Windows updater for ONE-G STC32G12K128. No ESP32 writes."""
import contextlib
from dataclasses import dataclass
import os
from pathlib import Path
import queue
import sys
import threading
import time

import stc
from stc import APP, identify_code, query_application


BUNDLED = Path(__file__).with_name("servo_pwm.hex")


@dataclass(frozen=True)
class Target:
    port: str     # COM name or HID path
    location: str | Path | None
    writer: bool

    @property
    def label(self):
        device = "USB Writer" if self.writer else self.port
        if isinstance(self.location, Path):
            return f"{device}  ·  USB {self.location.name}"
        return f"{device}  ·  {self.location or self.port}"


def targets():
    hid = stc.hid_module()
    ports = stc.cdc_ports()
    result = [Target(port, location, False) for port, location in ports.items()]
    for device in hid.enumerate(*stc.USB_ID):
        path = os.fsdecode(device["path"])
        result.append(Target(path, stc.writer_location(path), True))
    return result


def select_target(selected, devices):
    if selected:
        if selected not in devices:
            raise ValueError("选择的设备已变化，请刷新设备列表")
        return selected
    if len(devices) > 1:
        raise ValueError("检测到多个目标，请刷新并指定一块扩展板")
    return devices[0] if devices else None


def check_restart(location, expected, timeout=12):
    return stc.check_restart(location, expected, timeout, identify=query_application)


def run_operation(selected, code, cancelling, progress):
    target = select_target(selected, targets())
    if target is None:
        print("等待设备连接，最长 60 秒。直接插入扩展板 USB，正常使用 CDC 串口，无需按键。")
        end = time.monotonic() + 60
        while not cancelling.wait(0.25):
            if time.monotonic() >= end:
                raise ValueError("等待设备超时。请检查 USB 数据线和串口。没有 CDC 时可按住 SW1 插入 USB，识别到 Writer 后松开。")
            target = select_target(None, targets())
            if target:
                break
    if cancelling.is_set():
        return "已取消", "未写入固件"
    print("目标 " + target.label)
    if code is None and not target.writer:
        try:
            build = query_application(target.port)
        except stc.VersionUnsupported as exc:
            return "当前程序不支持查版本", str(exc) + " 本次未写入。仍可通过 CDC 尝试升级，无需按键。"
        if build:
            return "读取成功", f"{APP}  ·  {build}"
        return "应用未确认", "未收到有效的版本回复。请检查串口占用和 USB 连接，再点「读取设备」。"
    if code is not None:
        stc.serial_module()
    progress(2, "正在连接 USB Writer")
    args = {"path": target.port} if target.writer else {"port": target.port}
    with stc.UsbIsp(**args) as isp:
        if code is None:
            isp.probe()
            return "读取成功", "芯片与时钟信息见下方记录，尚未写入"
        if cancelling.is_set():
            return "已取消", "未擦除。请重新上电后重试"
        progress(4, "检查芯片并擦除，请勿断电")
        isp.flash(code, progress=lambda n, total: progress(
            5 + n * 89 // total, f"写入并检查应答  {n:,} / {total:,} 字节"))
    progress(96, "已收到完成应答，等待应用重启")
    confirmed, message = check_restart(target.location, identify_code(code))
    return ("升级成功" if confirmed else "写入完成，应用未确认"), message


class LogWriter:
    def __init__(self, events):
        self.events = events

    def write(self, line):
        if line.strip():
            self.events.put(("log", line.strip()))

    def flush(self):
        pass


def show_window():
    import tkinter as tk
    from tkinter import filedialog, messagebox, ttk
    root = tk.Tk()
    root.title("ONE-G  ·  STC 扩展板升级")
    root.configure(background="#f1f5f9")
    root.resizable(True, False)
    family = "Microsoft YaHei UI" if os.name == "nt" else "Noto Sans CJK SC"
    root.option_add("*Font", (family, 10))
    style = ttk.Style(root)
    style.configure("TButton", font=(family, 10), padding=6)
    style.configure("TCombobox", padding=6)
    style.configure("TFrame", background="#f1f5f9")
    style.configure("TLabel", font=(family, 10), background="#f1f5f9", foreground="#23364c")
    frame = ttk.Frame(root, padding=22)
    frame.grid(sticky="nsew")
    root.columnconfigure(0, weight=1)
    frame.columnconfigure(0, weight=1)

    def label(text, row, font=10, bold=False, color="#23364c"):
        item = ttk.Label(frame, text=text, foreground=color,
                         font=(family, font, "bold" if bold else "normal"))
        item.grid(row=row, column=0, columnspan=2, sticky="w", pady=(6, 4))
        return item

    label("ONE-G   /   STC 扩展板升级", 0, 16, True)
    label("STC32G12K128    ·    USB-C    ·    24 MHz    ·    仅用于舵机扩展板", 1, color="#425f7c")
    label("1    选择设备（正常使用 CDC 串口）", 2, 11, True)
    selector = ttk.Combobox(frame, state="readonly", width=48)
    selector.grid(row=3, column=0, sticky="ew", padx=(0, 8))
    label("2    待写入的 HEX 固件", 4, 11, True)
    file_label = ttk.Label(frame)
    file_label.grid(row=5, column=0, sticky="w")
    file_path = BUNDLED if BUNDLED.is_file() else stc.DEFAULT_HEX
    events = queue.Queue()
    cancel = threading.Event()
    devices = []
    busy = False
    message = label("就绪", 7, 11, True, "#155998")
    bar = ttk.Progressbar(frame, maximum=100)
    bar.grid(row=8, column=0, columnspan=2, sticky="ew", pady=(0, 8))
    log = tk.Text(frame, height=9, width=72, state="disabled", bg="#ffffff", fg="#1e3349",
                  relief="flat", padx=9, pady=8, wrap="char", font=(family, 9))
    log.grid(row=9, column=0, columnspan=2, sticky="ew")
    label("升级前断电拔下 H6 和各路外设，仅接扩展板 USB。写入中请勿断电或拔线。", 10, color="#895319")

    def log_line(text):
        log.configure(state="normal")
        log.insert("end", time.strftime("%H:%M:%S  ") + str(text) + "\n")
        log.see("end")
        log.configure(state="disabled")

    def refresh():
        nonlocal devices
        try:
            devices = targets()
        except Exception as exc:
            devices = []
            log_line(f"读取设备列表失败。{exc}")
            selector["values"] = ["设备列表不可用，请检查后刷新"]
            selector.current(0)
            return
        selector["values"] = ["自动识别 · 只连接一块扩展板"] + [t.label for t in devices]
        selector.current(1 if len(devices) == 1 else 0)
        if not devices:
            log_line("请直接插入扩展板 USB，点「刷新设备」。正常使用 CDC 串口，无需按键。")
        elif len(devices) == 1 and not devices[0].writer:
            log_line("已识别 CDC 串口。确认目标后可直接点「开始升级」，不用按 SW1。")
        else:
            log_line(f"检测到 {len(devices)} 个 STC 设备，请核对目标。")

    def select_file(path=None):
        nonlocal file_path
        if path is None:
            path = filedialog.askopenfilename(title="选择 STC32G12K128 固件", filetypes=[("Intel HEX", "*.hex")])
        if not path:
            return
        try:
            code = stc.load_image(Path(path))
            if Path(path) == BUNDLED and not identify_code(code):
                raise ValueError("内置固件标识无效")
        except (OSError, ValueError) as exc:
            messagebox.showerror("固件无效", str(exc))
            return
        file_path = Path(path)
        name = "内置固件" if file_path == BUNDLED else file_path.name[:26]
        file_label.configure(text=f"{name}   ·   {identify_code(code) or '外部版本'}   ·   {len(code):,} 字节")

    def update_busy(active):
        nonlocal busy
        busy = active
        for widget in buttons:
            widget.configure(state="disabled" if active else "normal")
        selector.configure(state="disabled" if active else "readonly")
        cancel_button.configure(state="normal" if active else "disabled")

    def worker(target, code):
        try:
            with contextlib.redirect_stdout(LogWriter(events)):
                outcome = run_operation(target, code, cancel,
                                        lambda value, title: events.put(("progress", value, title)))
        except Exception as exc:
            detail = str(exc)
            if sys.platform.startswith("linux") and getattr(exc, "errno", None) == 13:
                detail += "。请确认当前用户有串口读写权限。Ubuntu 可检查 dialout 用户组，加入后需注销并重新登录。"
            outcome = "操作失败", detail
        events.put(("done", *outcome))

    def start(write):
        index = selector.current()
        target = devices[index-1] if index > 0 else None
        code = None
        if write:
            try:
                code = stc.load_image(file_path)
            except (ValueError, OSError) as exc:
                messagebox.showerror("固件无效", str(exc))
                return
            if not messagebox.askokcancel("确认升级", f"将擦除所选 STC 扩展板的程序区并写入 {file_path.name}。"
                    "\n\n请确认只连接目标板，车轮和其他外设已断开。", default="cancel"):
                return
        cancel.clear()
        update_busy(True)
        message.configure(text="等待设备连接…", foreground="#155998")
        bar["value"] = 0
        threading.Thread(target=worker, args=(target, code), daemon=False).start()

    def poll():
        while not events.empty():
            event = events.get_nowait()
            if event[0] == "log":
                log_line(event[1])
            elif event[0] == "progress":
                cancel_button.configure(state="disabled")
                bar["value"] = event[1]
                message.configure(text=event[2])
            else:
                ok = event[1] in ("升级成功", "读取成功")
                if ok:
                    bar["value"] = 100
                message.configure(text=event[1], foreground="#156a46" if ok else "#9f4719")
                log_line(event[2])
                update_busy(False)
                if event[1].startswith(("升级成功", "写入完成")):
                    refresh()
        root.after(60, poll)

    refresh_button = ttk.Button(frame, text="刷新设备", command=refresh)
    refresh_button.grid(row=3, column=1, sticky="ew")
    browse = ttk.Button(frame, text="选择文件", command=select_file)
    browse.grid(row=5, column=1, sticky="ew")
    actions = ttk.Frame(frame)
    actions.grid(row=6, column=0, columnspan=2, sticky="ew", pady=(14, 4))
    buttons = [refresh_button, browse]
    for i, (title, callback) in enumerate([
            ("恢复内置", lambda: select_file(BUNDLED if BUNDLED.is_file() else stc.DEFAULT_HEX)),
            ("读取设备", lambda: start(False)), ("开始升级", lambda: start(True)),
            ("取消等待", cancel.set)]):
        actions.columnconfigure(i, weight=1, uniform="tools")
        button = ttk.Button(actions, text=title, command=callback)
        button.grid(row=0, column=i, sticky="ew", padx=3)
        buttons.append(button)
    cancel_button = buttons.pop()
    update_busy(False)
    root.protocol("WM_DELETE_WINDOW", lambda: log_line("请等待操作完成或点击取消等待。") if busy else root.destroy())
    select_file(file_path)
    refresh()
    poll()
    root.mainloop()


def self_check(image):
    """Check bundled native modules without enumerating, opening or resetting any USB device."""
    import tkinter
    hid = stc.hid_module()
    serial = stc.serial_module()
    code = stc.load_image(image)
    version = identify_code(code)
    if not version:
        raise ValueError("内置 HEX 缺少 ONE-G 应用版本标识")
    hid.device()  # Instantiate only. Never call open() during offline checks.
    tcl = tkinter.Tcl().eval("info patchlevel")
    print(f"{APP}  {version}  {len(code)} bytes  HID OK  PySerial {serial.VERSION}  Tcl/Tk {tcl}")


def main():
    image = BUNDLED if BUNDLED.is_file() else stc.DEFAULT_HEX
    if sys.argv[1:] == ["--check"]:
        self_check(image)
    elif sys.argv[1:] == ["--list"]:
        print("\n".join(target.label for target in targets()) or "未发现 STC 扩展板")
    elif len(sys.argv) > 1:
        stc.main(bundled_image=image)
    else:
        if sys.platform.startswith("linux") and not os.environ.get("DISPLAY"):
            raise ValueError("请在 Linux 桌面打开窗口，或用 --help 查看命令行用法。--check 可离线自检。")
        show_window()


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, ImportError) as exc:
        sys.exit(f"{Path(sys.argv[0]).name}: {exc}")
