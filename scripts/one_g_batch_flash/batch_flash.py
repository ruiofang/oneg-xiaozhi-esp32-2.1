"""Desktop UI for the ONE-G USB production flasher."""

import argparse
import csv
from dataclasses import dataclass
from datetime import datetime
import os
from pathlib import Path
from queue import Empty, SimpleQueue
import subprocess
import sys
import tempfile
from threading import Thread
import time
import tkinter as tk
from tkinter import filedialog, font, messagebox, ttk

from flash_core import FLASH_LAYOUT, Device, Firmware, flash_worker, run_flash, scan_devices

TOOL_DIR = Path(__file__).resolve().parent
REPO_DIR = TOOL_DIR.parent.parent
QUEUED = "等待烧录"
FAILED = "失败"
PASSED = "校验通过"
HOTPLUG_SETTLE_SECONDS = 0.75


def firmware_hint(firmware, bundled=False):
    if firmware.app_only:
        mode = f"OTA 应用更新 {firmware.version}"
        note = "保留设置和表情，仅适用于已有兼容固件的设备"
    else:
        mode = ("已内置完整固件 " if bundled else "完整固件烧录 ") + firmware.version
        note = "将写入资源分区，请先备份自制表情"
    return f"{mode} · 运行标识 {firmware.app_id} · {note}"


def startup_firmware_hint(source):
    """Show the selected image and write scope before any USB operation."""
    bundled = source == TOOL_DIR / "build" / "xiaozhi.bin"
    try:
        firmware = Firmware.load(source)
        return firmware_hint(firmware, bundled)
    except (OSError, ValueError, TypeError, KeyError) as error:
        return f"固件检查失败，请重新选择。{error}"


@dataclass
class Job:
    device: Device
    stage: str = QUEUED
    percent: int = 0
    attempt: int = 1
    detail: str = ""
    ready_at: float = 0


class BatchWindow:
    def __init__(self, root, source, logs):
        self.root = root
        self.log_root = logs
        self.source = tk.StringVar(value=str(source))
        self.parallel = tk.StringVar(value="4")
        self.baud = tk.StringVar(value="460800")
        self.image = tk.StringVar(value=startup_firmware_hint(source))
        self.source.trace_add("write", lambda *_: self.image.set("输入路径后按回车，核对烧录模式和运行标识。"))
        self.summary = tk.StringVar(value="选中已连接设备即可烧录。批量插入时可开启自动烧录。")
        self.selected_result = ""
        self.devices = {}
        self.jobs = {}
        self.rows = {}
        self.active = set()
        self.events = SimpleQueue()
        self.staging = None
        self.batch_dir = None
        self.accepting = False
        self.baseline = set()
        self.scan_error = ""

        root.title("ONE-G USB 批量烧录")
        root.minsize(770, 400)
        panel = ttk.Frame(root, padding=16)
        panel.pack(fill="both", expand=True)
        folder = ttk.Frame(panel)
        folder.pack(fill="x")
        ttk.Label(folder, text="固件路径").pack(side="left")
        self.entry = ttk.Entry(folder, textvariable=self.source)
        self.entry.bind("<Return>", lambda _: self.preview_firmware())
        self.entry.bind("<FocusOut>", lambda _: self.preview_firmware())
        self.entry.pack(side="left", fill="x", expand=True, padx=8)
        self.browse = ttk.Button(folder, text="选择文件", command=self.choose_file)
        self.browse.pack(side="left")
        self.browse_dir = ttk.Button(folder, text="选择目录", command=self.choose_directory)
        self.browse_dir.pack(side="left", padx=(6, 0))
        ttk.Label(panel, textvariable=self.image, wraplength=730).pack(anchor="w", pady=(8, 12))

        options = ttk.Frame(panel)
        options.pack(fill="x")
        ttk.Label(options, text="同时烧录").pack(side="left")
        self.slots = ttk.Spinbox(options, from_=1, to=16, textvariable=self.parallel, width=4)
        self.slots.pack(side="left", padx=(6, 14))
        ttk.Label(options, text="下载波特率").pack(side="left")
        self.rate = ttk.Combobox(
            options, values=("115200", "460800", "921600"), textvariable=self.baud,
            width=9, state="readonly",
        )
        self.rate.pack(side="left", padx=(6, 14))
        actions = ttk.Frame(panel)
        actions.pack(fill="x", pady=(8, 0))
        self.toggle_button = ttk.Button(actions, text="开始自动烧录", command=self.toggle)
        self.toggle_button.pack(side="left")
        self.flash_button = ttk.Button(actions, text="烧录所选", command=self.flash_selected, state="disabled")
        self.flash_button.pack(side="left", padx=6)
        self.log_button = ttk.Button(actions, text="打开日志", command=self.open_logs, state="disabled")
        self.log_button.pack(side="right")

        self.table = ttk.Frame(panel)
        self.table.pack(fill="both", expand=True, pady=12)
        body_font = font.nametofont("TkDefaultFont")
        heading_font = font.nametofont("TkHeadingFont")
        line_height = body_font.metrics("linespace")
        vertical_padding = max(4, line_height // 5)
        style = ttk.Style(root)
        style.configure("Flash.Treeview", font=body_font, rowheight=line_height + 2 * vertical_padding)
        style.configure("Flash.Treeview.Heading", font=heading_font, padding=(8, vertical_padding))

        widest_hex = max("0123456789ABCDEF", key=body_font.measure)
        writing_stages = tuple(
            prefix + label for _, _, label in FLASH_LAYOUT.values() for prefix in ("写入", "校验")
        )
        columns = {
            "usb": ("设备 MAC", (widest_hex * 12,), "w"),
            "port": ("USB 串口", ("COM123" if os.name == "nt" else "/dev/ttyACM123",), "w"),
            "stage": (
                "状态", (
                    QUEUED, PASSED, "连接下载模式", "USB 自动复位", "读取设备分区",
                    "更新启动槽位", "重启设备", *writing_stages,
                ), "center",
            ),
            "progress": ("进度", ("100%",), "center"),
            "detail": ("结果", ("各段校验通过，已触发重启", "已连接，可选择烧录"), "w"),
        }
        self.tree = ttk.Treeview(
            self.table, columns=tuple(columns), show="headings", selectmode="extended", style="Flash.Treeview",
        )
        vertical = ttk.Scrollbar(self.table, orient="vertical", command=self.tree.yview)
        horizontal = ttk.Scrollbar(self.table, orient="horizontal", command=self.tree.xview)
        self.tree.configure(yscrollcommand=vertical.set, xscrollcommand=horizontal.set)
        self.table.columnconfigure(0, weight=1)
        self.table.rowconfigure(0, weight=1)
        self.tree.grid(row=0, column=0, sticky="nsew")
        vertical.grid(row=0, column=1, sticky="ns")
        horizontal.grid(row=1, column=0, sticky="ew")
        for column, (label, examples, anchor) in columns.items():
            width = max(heading_font.measure(label), max(map(body_font.measure, examples))) + 20
            self.tree.heading(column, text=label)
            self.tree.column(column, width=width, minwidth=width, anchor=anchor, stretch=(column == "detail"))
        self.tree.bind("<<TreeviewSelect>>", self.update_selection)
        self.tree.tag_configure(PASSED, foreground="#116530")
        self.tree.tag_configure(FAILED, foreground="#a82323")
        summary = ttk.Label(panel, textvariable=self.summary, justify="left")
        summary.pack(before=self.table, side="bottom", fill="x")
        summary.bind("<Configure>", lambda event: summary.configure(wraplength=event.width))

        self.result_frame = ttk.Frame(panel)
        self.result_text = tk.Text(
            self.result_frame, width=1, height=2, wrap="word", font=body_font, state="disabled",
            borderwidth=0, highlightthickness=0, padx=6, pady=4,
        )
        result_scroll = ttk.Scrollbar(self.result_frame, orient="vertical", command=self.result_text.yview)
        self.result_text.configure(yscrollcommand=result_scroll.set)
        result_scroll.pack(side="right", fill="y")
        self.result_text.pack(side="left", fill="both", expand=True)

        root.protocol("WM_DELETE_WINDOW", self.close)
        self.poll_id = root.after_idle(self.tick)

    def preview_firmware(self):
        if not self.staging:
            self.image.set(startup_firmware_hint(Path(self.source.get())))

    def choose_file(self):
        source = Path(self.source.get()).expanduser()
        chosen = filedialog.askopenfilename(
            parent=self.root, initialdir=source if source.is_dir() else source.parent,
            initialfile=source.name if source.is_file() else "",
            filetypes=(("应用固件", ("*.bin", "*.elf")),),
        )
        if chosen:
            self.source.set(chosen)
            self.preview_firmware()

    def choose_directory(self):
        source = Path(self.source.get()).expanduser()
        chosen = filedialog.askdirectory(
            parent=self.root, initialdir=source if source.is_dir() else source.parent,
        )
        if chosen:
            self.source.set(chosen)
            self.preview_firmware()

    def toggle(self):
        if self.accepting:
            self.accepting = False
            self.toggle_button.configure(text="等待任务结束", state="disabled")
            return
        if not self.scan():
            messagebox.showerror("USB 扫描失败", self.scan_error, parent=self.root)
            return
        if not self.staging and self.begin_batch():
            self.baseline = set(self.devices)
            self.accepting = True
            self.toggle_button.configure(text="停止自动烧录", state="normal")

    def begin_batch(self):
        staging = None
        try:
            limit = int(self.parallel.get())
            baud = int(self.baud.get())
            if not 1 <= limit <= 16 or baud not in (115200, 460800, 921600):
                raise ValueError("请选择 1 至 16 路并行和有效的下载波特率。")
            firmware = Firmware.load(self.source.get())
            staging = tempfile.TemporaryDirectory(prefix="one-g-firmware-")
            firmware = firmware.snapshot(staging.name)
            self.log_root.mkdir(parents=True, exist_ok=True)
            stamp = datetime.now().strftime("%Y%m%d-%H%M%S")
            batch_dir = Path(tempfile.mkdtemp(prefix=stamp + "-", dir=self.log_root))
            with (batch_dir / "批次结果.csv").open("w", encoding="utf-8-sig", newline="") as log:
                csv.writer(log).writerow(("时间", "固件版本", "固件SHA256", "设备MAC", "串口", "第几次", "结果", "详情"))
        except (OSError, ValueError, TypeError, KeyError) as error:
            if staging:
                staging.cleanup()
            messagebox.showerror("无法开始", str(error), parent=self.root)
            return False

        self.firmware, self.limit, self.speed = firmware, limit, baud
        self.staging, self.batch_dir = staging, batch_dir
        self.jobs.clear()
        self.image.set(firmware_hint(firmware))
        self.toggle_button.configure(state="disabled")
        self.log_button.configure(state="normal")
        for widget in (self.entry, self.browse, self.browse_dir, self.slots, self.rate):
            widget.configure(state="disabled")
        return True

    def selected_devices(self):
        return [
            self.devices[serial] for serial in self.tree.selection()
            if serial in self.devices and serial not in self.active
            and (serial not in self.jobs or self.jobs[serial].stage != QUEUED)
        ]

    def update_selection(self, _event=None):
        enabled = not self.scan_error and self.selected_devices()
        self.flash_button.configure(state="normal" if enabled else "disabled")
        selection = self.tree.selection()
        row = self.rows.get(selection[0]) if len(selection) == 1 else None
        result = row[-1] if row else ""
        if result != self.selected_result:
            self.selected_result = result
            self.result_text.configure(state="normal")
            self.result_text.delete("1.0", "end")
            self.result_text.insert("1.0", result)
            self.result_text.configure(state="disabled")
            if result:
                self.result_frame.pack(before=self.table, side="bottom", fill="x", pady=(0, 6))
            else:
                self.result_frame.pack_forget()

    def flash_selected(self):
        if not self.scan():
            messagebox.showerror("USB 扫描失败", self.scan_error, parent=self.root)
            return
        selected = self.selected_devices()
        if not selected or (self.staging is None and not self.begin_batch()):
            return
        for device in selected:
            previous = self.jobs.get(device.serial)
            self.jobs[device.serial] = Job(device, attempt=previous.attempt + 1 if previous else 1)
        self.refresh_rows()
        self.update_selection()

    def scan(self):
        try:
            self.devices = scan_devices()
            self.scan_error = ""
            return True
        except OSError as error:
            self.scan_error = str(error)
            return False

    def tick(self):
        try:
            self.receive_events()
            self.scan()
            if self.staging:
                self.update_batch()
            self.refresh_rows()
            self.update_selection()
            self.update_summary()
        finally:
            self.poll_id = self.root.after(250, self.tick)

    def update_batch(self):
        now = time.monotonic()
        if self.accepting and not self.scan_error:
            for serial, device in self.devices.items():
                if serial not in self.baseline and serial not in self.jobs:
                    self.jobs[serial] = Job(device, ready_at=now + HOTPLUG_SETTLE_SECONDS)

        if not self.scan_error:
            for job in self.jobs.values():
                if len(self.active) >= self.limit:
                    break
                if job.stage != QUEUED or job.ready_at > now:
                    continue
                device = self.devices.get(job.device.serial)
                if device is None:
                    self.finish(job, "排队期间设备已拔出。")
                else:
                    self.start_job(job, device)

        if not self.accepting and not self.active and not any(job.stage == QUEUED for job in self.jobs.values()):
            self.staging.cleanup()
            self.staging = None
            self.toggle_button.configure(text="开始自动烧录", state="normal")
            for widget in (self.entry, self.browse, self.browse_dir, self.slots):
                widget.configure(state="normal")
            self.rate.configure(state="readonly")

    def update_summary(self):
        passed = sum(job.stage == PASSED for job in self.jobs.values())
        failed = sum(job.stage == FAILED for job in self.jobs.values())
        queued = sum(job.stage == QUEUED for job in self.jobs.values())
        mode = "自动烧录开启" if self.accepting else "手动选择设备"
        summary = f"{mode}　｜　已连接 {len(self.devices)}　排队 {queued}　进行中 {len(self.active)}　通过 {passed}　失败 {failed}"
        if self.scan_error:
            summary += "　｜　USB 扫描失败 " + self.scan_error
        self.summary.set(summary)

    def start_job(self, job, device):
        job.device = device
        job.stage = "连接设备"
        self.active.add(device.serial)
        logfile = self.batch_dir / f"{device.serial}-{job.attempt:02}.log"

        def worker():
            def report(stage, percent):
                self.events.put((device.serial, stage, percent))

            try:
                error = run_flash(self.firmware, device, self.speed, logfile, report)
            except Exception as error_detail:
                error = str(error_detail)
            self.events.put((device.serial, None, error))

        Thread(target=worker, name=device.serial, daemon=True).start()

    def receive_events(self):
        while True:
            try:
                serial, stage, value = self.events.get_nowait()
            except Empty:
                return
            job = self.jobs[serial]
            if stage is None:
                self.active.remove(serial)
                self.finish(job, value)
            else:
                job.stage = stage
                job.percent = max(job.percent, value)

    def finish(self, job, error):
        job.stage = FAILED if error else PASSED
        job.detail = error or "各段校验通过，已触发重启"
        if not error:
            job.percent = 100
        try:
            with (self.batch_dir / "批次结果.csv").open("a", encoding="utf-8-sig", newline="") as log:
                csv.writer(log).writerow((
                    datetime.now().isoformat(timespec="seconds"), self.firmware.version,
                    self.firmware.sha256, job.device.serial, job.device.port, job.attempt,
                    job.stage, job.detail,
                ))
        except OSError as log_error:
            self.image.set(f"记录批次结果失败  {log_error}")

    def refresh_rows(self):
        rows = {}
        for serial in self.devices | self.jobs:
            device = self.devices.get(serial)
            job = self.jobs.get(serial)
            if job:
                port = device.port if device else job.device.port
                detail = job.detail
                if device is None and job.stage in (PASSED, FAILED):
                    detail = f"已拔出 · {detail}"
                values = (serial, port, job.stage, f"{job.percent}%", detail)
            else:
                values = (serial, device.port, "待选择", "—", "已连接，可选择烧录")
            rows[serial] = values
            if serial not in self.rows:
                self.tree.insert("", "end", iid=serial, values=values, tags=(values[2],))
            elif values != self.rows[serial]:
                self.tree.item(serial, values=values, tags=(values[2],))
        for serial in self.rows.keys() - rows.keys():
            self.tree.delete(serial)
        self.rows = rows

    def open_logs(self):
        try:
            if os.name == "nt":
                os.startfile(self.batch_dir)
            else:
                subprocess.Popen(["xdg-open", str(self.batch_dir)], start_new_session=True)
        except OSError:
            messagebox.showinfo("日志位置", str(self.batch_dir), parent=self.root)

    def close(self):
        if self.active:
            messagebox.showinfo("正在烧录", "请等待当前设备完成后关闭。", parent=self.root)
            return
        if self.staging:
            self.staging.cleanup()
        self.root.after_cancel(self.poll_id)
        self.root.destroy()


def main():
    bundled = TOOL_DIR / "build" / "xiaozhi.bin"
    default = bundled if bundled.is_file() else REPO_DIR / "build" / "xiaozhi.bin"
    logs = Path.home() / ".local/state/one-g-batch-flash"
    if os.name == "nt":
        local_app_data = os.environ.get("LOCALAPPDATA") or Path.home() / "AppData" / "Local"
        logs = Path(local_app_data) / "ONE-G" / "BatchFlash" / "Logs"
    parser = argparse.ArgumentParser(description="ONE-G ESP32-S3 USB 批量烧录")
    parser.add_argument("--firmware", type=Path, default=default, help="独立 OTA .bin、构建 .bin/.elf 或 ESP-IDF 编译目录")
    parser.add_argument("--logs", type=Path, default=logs)
    parser.add_argument("--check", action="store_true", help="仅检查固件文件")
    args = parser.parse_args()
    if args.check:
        try:
            firmware = Firmware.load(args.firmware)
        except (OSError, ValueError, KeyError, TypeError) as error:
            parser.exit(1, f"固件检查失败：{error}\n")
        print(firmware_hint(firmware, args.firmware == bundled))
        print(f"{firmware.version}    SHA-256 {firmware.sha256}")
        for segment in firmware.segments:
            address = "设备备用 OTA 槽" if segment.offset is None else f"{segment.offset:#08x}"
            print(f"{address}    {segment.size:>8}    {segment.path.name}")
        return
    root = tk.Tk()
    BatchWindow(root, args.firmware, args.logs.expanduser().resolve())
    root.mainloop()


if __name__ == "__main__":
    if getattr(sys, "frozen", False) and sys.argv[1:2] == ["--flash-worker"]:
        # A single-file Linux build launches itself instead of a host interpreter.
        sys.stdout.reconfigure(encoding="utf-8", line_buffering=True)
        sys.stderr.reconfigure(encoding="utf-8", line_buffering=True)
        flash_worker(sys.argv[2:])
    else:
        main()
