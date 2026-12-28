"""Standalone Windows updater for ONE-G STC32G12K128. No ESP32 writes."""
import contextlib
from dataclasses import dataclass
from pathlib import Path
import queue
import sys
import threading
import time

import stc
from stc import APP, identify_code, query_application
import windows_usb


BUNDLED = Path(__file__).with_name("servo_pwm.hex")


@dataclass(frozen=True)
class Target:
    port: str     # COM name or HID path
    location: str
    writer: bool

    @property
    def label(self):
        device = "USB Writer" if self.writer else self.port
        return f"{device}  ·  {self.location or self.port}"


def targets():
    import hid
    ports = windows_usb.cdc_ports(stc.CDC_USB_ID)
    result = [Target(port, location, False) for port, location in ports.items()]
    for device in hid.enumerate(*stc.USB_ID):
        path = device["path"].decode("utf-8")
        result.append(Target(path, windows_usb.usb_location(path, stc.USB_ID), True))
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
    return stc.check_restart(location, expected, timeout,
                             ports=lambda: windows_usb.cdc_ports(stc.CDC_USB_ID),
                             identify=query_application)

def run_operation(selected, code, cancelling, progress):
    target = select_target(selected, targets())
    if target is None:
        print("等待 60 秒。按住 SW1 给扩展板重新上电，识别为 USB Writer 后松开。")
        end = time.monotonic() + 60
        while not cancelling.wait(0.25):
            if time.monotonic() >= end:
                raise ValueError("等待设备超时。请检查数据线和 SW1")
            target = select_target(None, targets())
            if target:
                break
    if cancelling.is_set():
        return "已取消", "未写入固件"
    print("目标 " + target.label)
    if code is None and not target.writer:
        build = query_application(target.port)
        if build:
            return "读取成功", f"{APP}  ·  {build}"
        return "应用未确认", "旧固件可能不支持查询。按住 SW1 重新上电后可读取芯片"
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
    root.option_add("*Font", ("Microsoft YaHei UI", 10))
    style = ttk.Style(root)
    style.configure("TButton", font=("Microsoft YaHei UI", 10), padding=6)
    style.configure("TCombobox", padding=6)
    style.configure("TFrame", background="#f1f5f9")
    style.configure("TLabel", font=("Microsoft YaHei UI", 10), background="#f1f5f9", foreground="#23364c")
    frame = ttk.Frame(root, padding=22)
    frame.grid(sticky="nsew")
    root.columnconfigure(0, weight=1)
    frame.columnconfigure(0, weight=1)

    def label(text, row, font=10, bold=False, color="#23364c"):
        item = ttk.Label(frame, text=text, foreground=color,
                         font=("Microsoft YaHei UI", font, "bold" if bold else "normal"))
        item.grid(row=row, column=0, columnspan=2, sticky="w", pady=(6, 4))
        return item

    label("ONE-G   /   STC 扩展板升级", 0, 16, True)
    label("STC32G12K128    ·    USB-C    ·    24 MHz    ·    仅用于舵机扩展板", 1, color="#425f7c")
    label("1    选择设备", 2, 11, True)
    selector = ttk.Combobox(frame, state="readonly", width=48)
    selector.grid(row=3, column=0, sticky="ew", padx=(0, 8))
    label("2    选择 HEX 固件", 4, 11, True)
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
                  relief="flat", padx=9, pady=8, wrap="char", font=("Microsoft YaHei UI", 9))
    log.grid(row=9, column=0, columnspan=2, sticky="ew")
    label("升级前断开车轮、舵机和灯带。写入中请勿断电或拔线。", 10, color="#895319")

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
        selector["values"] = ["自动识别 · 只连接一块扩展板"] + [t.label for t in devices]
        selector.current(1 if len(devices) == 1 else 0)
        log_line(f"检测到 {len(devices)} 个 STC 设备。" if devices else
                 "未发现设备。可点“开始升级”，按住 SW1 重新上电，识别后松开。")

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
            outcome = "操作失败", str(exc)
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


if __name__ == "__main__":
    if "--check" in sys.argv:
        print(identify_code(stc.load_image(BUNDLED if BUNDLED.is_file() else stc.DEFAULT_HEX)))
    else:
        show_window()
