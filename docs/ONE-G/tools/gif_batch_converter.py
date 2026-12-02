#!/usr/bin/env python3
"""批量 GIF 尺寸/帧率/调色板转换工具。

依赖：Python 3 + Tkinter + FFmpeg（无需第三方 Python 包）。
运行：python3 docs/ONE-G/tools/gif_batch_converter.py
"""

from __future__ import annotations

import queue
import re
import shutil
import subprocess
import threading
import tkinter as tk
from dataclasses import dataclass
from pathlib import Path
from tkinter import colorchooser, filedialog, messagebox, ttk
from typing import Iterable, Optional


APP_TITLE = "ONE-G GIF 批量转换工具"
GIF_PATTERN = "*.gif"


@dataclass(frozen=True)
class ConversionOptions:
    width: int
    height: int
    fps: int
    colors: int
    resize_mode: str
    dither: str
    background: str
    prefix: str
    suffix: str
    infinite_loop: bool
    overwrite: bool


def ffmpeg_color(value: str) -> str:
    """将 Tk 的 #RRGGBB 颜色转成 FFmpeg 更稳定的 0xRRGGBB 格式。"""
    value = value.strip()
    if re.fullmatch(r"#[0-9a-fA-F]{6}", value):
        return "0x" + value[1:]
    if re.fullmatch(r"0x[0-9a-fA-F]{6}", value):
        return value
    raise ValueError("背景色必须为 #RRGGBB 格式")


def build_video_filter(options: ConversionOptions) -> str:
    """生成可同时完成缩放、帧率和 GIF 调色板优化的滤镜链。"""
    width, height = options.width, options.height
    background = ffmpeg_color(options.background)

    if options.resize_mode == "stretch":
        resize = f"scale={width}:{height}:flags=lanczos"
    elif options.resize_mode == "cover":
        resize = (
            f"scale={width}:{height}:force_original_aspect_ratio=increase:flags=lanczos,"
            f"crop={width}:{height}"
        )
    else:
        resize = (
            f"scale={width}:{height}:force_original_aspect_ratio=decrease:flags=lanczos,"
            f"pad={width}:{height}:(ow-iw)/2:(oh-ih)/2:color={background}"
        )

    palette = (
        f"{resize},fps={options.fps},split[s0][s1];"
        f"[s0]palettegen=max_colors={options.colors}:stats_mode=diff[p];"
        f"[s1][p]paletteuse=dither={options.dither}:diff_mode=rectangle"
    )
    if options.dither == "bayer":
        palette += ":bayer_scale=4"
    return palette


def build_ffmpeg_command(
    ffmpeg: str, source: Path, destination: Path, options: ConversionOptions
) -> list[str]:
    return [
        ffmpeg,
        "-hide_banner",
        "-loglevel",
        "error",
        "-y" if options.overwrite else "-n",
        "-i",
        str(source),
        "-vf",
        build_video_filter(options),
        "-gifflags",
        "+transdiff",
        "-loop",
        "0" if options.infinite_loop else "-1",
        str(destination),
    ]


class GifBatchConverterApp:
    def __init__(self, root: tk.Tk) -> None:
        self.root = root
        self.root.title(APP_TITLE)
        self.root.minsize(850, 690)

        self.files: list[Path] = []
        self.events: queue.Queue[tuple[str, object]] = queue.Queue()
        self.worker: Optional[threading.Thread] = None
        self.process: Optional[subprocess.Popen[str]] = None
        self.cancel_event = threading.Event()

        self.output_dir = tk.StringVar()
        self.width = tk.StringVar(value="160")
        self.height = tk.StringVar(value="160")
        self.fps = tk.StringVar(value="10")
        self.colors = tk.StringVar(value="48")
        self.resize_mode = tk.StringVar(value="contain")
        self.dither = tk.StringVar(value="none")
        self.background = tk.StringVar(value="#000000")
        self.prefix = tk.StringVar(value="")
        self.suffix = tk.StringVar(value="_converted")
        self.infinite_loop = tk.BooleanVar(value=True)
        self.overwrite = tk.BooleanVar(value=False)
        self.recursive = tk.BooleanVar(value=False)
        self.status = tk.StringVar(value="请添加 GIF 文件")

        self._build_ui()
        self.root.after(100, self._drain_events)
        self.root.protocol("WM_DELETE_WINDOW", self._on_close)

        if shutil.which("ffmpeg") is None:
            self.root.after(
                150,
                lambda: messagebox.showerror(
                    "缺少 FFmpeg", "未找到 ffmpeg，请先安装并加入 PATH。"
                ),
            )

    def _build_ui(self) -> None:
        outer = ttk.Frame(self.root, padding=10)
        outer.pack(fill=tk.BOTH, expand=True)

        source_box = ttk.LabelFrame(outer, text="1. 输入 GIF", padding=8)
        source_box.pack(fill=tk.BOTH, expand=True)

        buttons = ttk.Frame(source_box)
        buttons.pack(fill=tk.X, pady=(0, 6))
        ttk.Button(buttons, text="添加文件", command=self._add_files).pack(side=tk.LEFT)
        ttk.Button(buttons, text="添加目录", command=self._add_directory).pack(
            side=tk.LEFT, padx=6
        )
        ttk.Button(buttons, text="移除选中", command=self._remove_selected).pack(
            side=tk.LEFT
        )
        ttk.Button(buttons, text="清空", command=self._clear_files).pack(side=tk.LEFT, padx=6)
        ttk.Checkbutton(buttons, text="搜索子目录", variable=self.recursive).pack(
            side=tk.LEFT, padx=(12, 0)
        )
        self.file_count_label = ttk.Label(buttons, text="0 个文件")
        self.file_count_label.pack(side=tk.RIGHT)

        list_frame = ttk.Frame(source_box)
        list_frame.pack(fill=tk.BOTH, expand=True)
        self.file_list = tk.Listbox(list_frame, height=9, selectmode=tk.EXTENDED)
        scrollbar = ttk.Scrollbar(list_frame, orient=tk.VERTICAL, command=self.file_list.yview)
        self.file_list.configure(yscrollcommand=scrollbar.set)
        self.file_list.pack(side=tk.LEFT, fill=tk.BOTH, expand=True)
        scrollbar.pack(side=tk.RIGHT, fill=tk.Y)

        output_box = ttk.LabelFrame(outer, text="2. 输出目录", padding=8)
        output_box.pack(fill=tk.X, pady=8)
        ttk.Entry(output_box, textvariable=self.output_dir).pack(
            side=tk.LEFT, fill=tk.X, expand=True
        )
        ttk.Button(output_box, text="浏览", command=self._choose_output_dir).pack(
            side=tk.LEFT, padx=(6, 0)
        )

        settings = ttk.LabelFrame(outer, text="3. 转换参数", padding=8)
        settings.pack(fill=tk.X)
        for column in range(6):
            settings.columnconfigure(column, weight=1 if column in (1, 3, 5) else 0)

        ttk.Label(settings, text="宽度:").grid(row=0, column=0, sticky=tk.E, padx=4, pady=4)
        ttk.Entry(settings, textvariable=self.width, width=9).grid(
            row=0, column=1, sticky=tk.W, padx=4, pady=4
        )
        ttk.Label(settings, text="高度:").grid(row=0, column=2, sticky=tk.E, padx=4, pady=4)
        ttk.Entry(settings, textvariable=self.height, width=9).grid(
            row=0, column=3, sticky=tk.W, padx=4, pady=4
        )
        ttk.Label(settings, text="帧率 FPS:").grid(row=0, column=4, sticky=tk.E, padx=4, pady=4)
        ttk.Entry(settings, textvariable=self.fps, width=9).grid(
            row=0, column=5, sticky=tk.W, padx=4, pady=4
        )

        ttk.Label(settings, text="颜色数:").grid(row=1, column=0, sticky=tk.E, padx=4, pady=4)
        ttk.Combobox(
            settings,
            textvariable=self.colors,
            values=("256", "128", "64", "48", "40", "32", "24", "16"),
            width=8,
            state="readonly",
        ).grid(row=1, column=1, sticky=tk.W, padx=4, pady=4)
        ttk.Label(settings, text="缩放方式:").grid(row=1, column=2, sticky=tk.E, padx=4, pady=4)
        ttk.Combobox(
            settings,
            textvariable=self.resize_mode,
            values=("contain", "cover", "stretch"),
            width=10,
            state="readonly",
        ).grid(row=1, column=3, sticky=tk.W, padx=4, pady=4)
        ttk.Label(settings, text="抖动:").grid(row=1, column=4, sticky=tk.E, padx=4, pady=4)
        ttk.Combobox(
            settings,
            textvariable=self.dither,
            values=("none", "bayer", "floyd_steinberg", "sierra2_4a"),
            width=15,
            state="readonly",
        ).grid(row=1, column=5, sticky=tk.W, padx=4, pady=4)

        ttk.Label(settings, text="背景色:").grid(row=2, column=0, sticky=tk.E, padx=4, pady=4)
        color_frame = ttk.Frame(settings)
        color_frame.grid(row=2, column=1, sticky=tk.W, padx=4, pady=4)
        ttk.Entry(color_frame, textvariable=self.background, width=9).pack(side=tk.LEFT)
        ttk.Button(color_frame, text="选择", width=5, command=self._choose_color).pack(
            side=tk.LEFT, padx=(4, 0)
        )
        ttk.Label(settings, text="前缀:").grid(row=2, column=2, sticky=tk.E, padx=4, pady=4)
        ttk.Entry(settings, textvariable=self.prefix, width=14).grid(
            row=2, column=3, sticky=tk.W, padx=4, pady=4
        )
        ttk.Label(settings, text="后缀:").grid(row=2, column=4, sticky=tk.E, padx=4, pady=4)
        ttk.Entry(settings, textvariable=self.suffix, width=14).grid(
            row=2, column=5, sticky=tk.W, padx=4, pady=4
        )

        flags = ttk.Frame(settings)
        flags.grid(row=3, column=0, columnspan=6, sticky=tk.W, pady=(5, 0))
        ttk.Checkbutton(flags, text="无限循环", variable=self.infinite_loop).pack(side=tk.LEFT)
        ttk.Checkbutton(flags, text="覆盖已有文件", variable=self.overwrite).pack(
            side=tk.LEFT, padx=16
        )
        ttk.Label(
            flags,
            text="contain=等比完整显示  cover=等比铺满裁剪  stretch=拉伸",
        ).pack(side=tk.LEFT, padx=8)

        action_box = ttk.Frame(outer)
        action_box.pack(fill=tk.X, pady=8)
        self.start_button = ttk.Button(
            action_box, text="开始批量转换", command=self._start_conversion
        )
        self.start_button.pack(side=tk.LEFT)
        self.cancel_button = ttk.Button(
            action_box, text="取消", command=self._cancel_conversion, state=tk.DISABLED
        )
        self.cancel_button.pack(side=tk.LEFT, padx=6)
        self.progress = ttk.Progressbar(action_box, mode="determinate")
        self.progress.pack(side=tk.LEFT, fill=tk.X, expand=True, padx=8)
        ttk.Label(action_box, textvariable=self.status).pack(side=tk.RIGHT)

        log_box = ttk.LabelFrame(outer, text="日志", padding=6)
        log_box.pack(fill=tk.BOTH, expand=True)
        self.log = tk.Text(log_box, height=9, wrap=tk.WORD, state=tk.DISABLED)
        log_scroll = ttk.Scrollbar(log_box, orient=tk.VERTICAL, command=self.log.yview)
        self.log.configure(yscrollcommand=log_scroll.set)
        self.log.pack(side=tk.LEFT, fill=tk.BOTH, expand=True)
        log_scroll.pack(side=tk.RIGHT, fill=tk.Y)

    def _add_files(self) -> None:
        names = filedialog.askopenfilenames(
            title="选择 GIF 文件", filetypes=[("GIF 动画", "*.gif"), ("所有文件", "*")]
        )
        self._append_files(Path(name) for name in names)

    def _add_directory(self) -> None:
        name = filedialog.askdirectory(title="选择包含 GIF 的目录")
        if not name:
            return
        directory = Path(name)
        iterator = directory.rglob(GIF_PATTERN) if self.recursive.get() else directory.glob(GIF_PATTERN)
        self._append_files(iterator)

    def _append_files(self, paths: Iterable[Path]) -> None:
        known = {path.resolve() for path in self.files}
        added = 0
        for path in paths:
            if not path.is_file() or path.suffix.lower() != ".gif":
                continue
            resolved = path.resolve()
            if resolved in known:
                continue
            known.add(resolved)
            self.files.append(resolved)
            added += 1

        self.files.sort(key=lambda item: str(item).lower())
        self._refresh_file_list()
        if added and not self.output_dir.get():
            self.output_dir.set(str(self.files[0].parent / "gif_output"))

    def _remove_selected(self) -> None:
        selected = set(self.file_list.curselection())
        self.files = [path for index, path in enumerate(self.files) if index not in selected]
        self._refresh_file_list()

    def _clear_files(self) -> None:
        self.files.clear()
        self._refresh_file_list()

    def _refresh_file_list(self) -> None:
        self.file_list.delete(0, tk.END)
        for path in self.files:
            self.file_list.insert(tk.END, str(path))
        self.file_count_label.configure(text=f"{len(self.files)} 个文件")
        self.status.set(f"已选择 {len(self.files)} 个 GIF")

    def _choose_output_dir(self) -> None:
        name = filedialog.askdirectory(title="选择输出目录")
        if name:
            self.output_dir.set(name)

    def _choose_color(self) -> None:
        _, value = colorchooser.askcolor(color=self.background.get(), title="选择填充背景色")
        if value:
            self.background.set(value.upper())

    @staticmethod
    def _parse_integer(value: str, name: str, minimum: int, maximum: int) -> int:
        try:
            number = int(value)
        except ValueError as exc:
            raise ValueError(f"{name}必须是整数") from exc
        if not minimum <= number <= maximum:
            raise ValueError(f"{name}必须在 {minimum}~{maximum} 之间")
        return number

    def _read_options(self) -> ConversionOptions:
        return ConversionOptions(
            width=self._parse_integer(self.width.get(), "宽度", 1, 4096),
            height=self._parse_integer(self.height.get(), "高度", 1, 4096),
            fps=self._parse_integer(self.fps.get(), "帧率", 1, 120),
            colors=self._parse_integer(self.colors.get(), "颜色数", 2, 256),
            resize_mode=self.resize_mode.get(),
            dither=self.dither.get(),
            background=self.background.get(),
            prefix=self.prefix.get(),
            suffix=self.suffix.get(),
            infinite_loop=self.infinite_loop.get(),
            overwrite=self.overwrite.get(),
        )

    def _start_conversion(self) -> None:
        if self.worker and self.worker.is_alive():
            return
        if not self.files:
            messagebox.showwarning("未选择文件", "请先添加至少一个 GIF 文件。")
            return
        ffmpeg = shutil.which("ffmpeg")
        if ffmpeg is None:
            messagebox.showerror("缺少 FFmpeg", "未找到 ffmpeg，请先安装并加入 PATH。")
            return
        try:
            options = self._read_options()
            ffmpeg_color(options.background)
        except ValueError as exc:
            messagebox.showerror("参数错误", str(exc))
            return

        output_dir_text = self.output_dir.get().strip()
        if not output_dir_text:
            messagebox.showwarning("未选择输出目录", "请选择输出目录。")
            return
        output_dir = Path(output_dir_text).expanduser().resolve()
        try:
            output_dir.mkdir(parents=True, exist_ok=True)
        except OSError as exc:
            messagebox.showerror("无法创建目录", str(exc))
            return

        self.cancel_event.clear()
        self.progress.configure(maximum=len(self.files), value=0)
        self.start_button.configure(state=tk.DISABLED)
        self.cancel_button.configure(state=tk.NORMAL)
        self._set_log("")
        self.status.set("正在转换…")
        files = list(self.files)
        self.worker = threading.Thread(
            target=self._convert_worker,
            args=(ffmpeg, files, output_dir, options),
            daemon=True,
        )
        self.worker.start()

    def _convert_worker(
        self,
        ffmpeg: str,
        files: list[Path],
        output_dir: Path,
        options: ConversionOptions,
    ) -> None:
        converted = skipped = failed = 0
        total_before = total_after = 0

        for index, source in enumerate(files, 1):
            if self.cancel_event.is_set():
                break
            destination = output_dir / f"{options.prefix}{source.stem}{options.suffix}.gif"
            try:
                if source.resolve() == destination.resolve():
                    raise ValueError("输出路径与输入文件相同，请设置前缀/后缀或其他目录")
                if destination.exists() and not options.overwrite:
                    skipped += 1
                    self.events.put(("log", f"跳过已存在: {destination.name}"))
                else:
                    self.events.put(("status", f"转换 {index}/{len(files)}: {source.name}"))
                    command = build_ffmpeg_command(ffmpeg, source, destination, options)
                    self.process = subprocess.Popen(
                        command,
                        stdout=subprocess.DEVNULL,
                        stderr=subprocess.PIPE,
                        text=True,
                        encoding="utf-8",
                        errors="replace",
                    )
                    _, stderr = self.process.communicate()
                    return_code = self.process.returncode
                    self.process = None
                    if self.cancel_event.is_set():
                        destination.unlink(missing_ok=True)
                        break
                    if return_code != 0:
                        destination.unlink(missing_ok=True)
                        detail = "\n".join(stderr.strip().splitlines()[-8:])
                        raise RuntimeError(detail or f"FFmpeg 退出码 {return_code}")

                    before = source.stat().st_size
                    after = destination.stat().st_size
                    total_before += before
                    total_after += after
                    converted += 1
                    ratio = (1 - after / before) * 100 if before else 0
                    self.events.put(
                        (
                            "log",
                            f"完成: {source.name} -> {destination.name} "
                            f"({before / 1024:.1f} KiB -> {after / 1024:.1f} KiB, {ratio:+.1f}%)",
                        )
                    )
            except Exception as exc:  # 单文件失败不中断整批任务
                failed += 1
                self.events.put(("log", f"失败: {source.name}\n  {exc}"))
            finally:
                self.events.put(("progress", index))

        cancelled = self.cancel_event.is_set()
        saved = total_before - total_after
        result_label = "已取消" if cancelled else "转换完成"
        summary = f"{result_label}: 成功 {converted}，跳过 {skipped}，失败 {failed}"
        if converted:
            size_label = "减少" if saved >= 0 else "增加"
            summary += f"，合计{size_label} {abs(saved) / 1024:.1f} KiB"
        self.events.put(("done", (summary, failed, cancelled)))

    def _cancel_conversion(self) -> None:
        self.cancel_event.set()
        process = self.process
        if process and process.poll() is None:
            process.terminate()
        self.status.set("正在取消…")
        self.cancel_button.configure(state=tk.DISABLED)

    def _drain_events(self) -> None:
        try:
            while True:
                event, payload = self.events.get_nowait()
                if event == "log":
                    self._append_log(str(payload))
                elif event == "status":
                    self.status.set(str(payload))
                elif event == "progress":
                    self.progress.configure(value=int(payload))
                elif event == "done":
                    summary, failed, cancelled = payload  # type: ignore[misc]
                    self.status.set(str(summary))
                    self._append_log(str(summary))
                    self.start_button.configure(state=tk.NORMAL)
                    self.cancel_button.configure(state=tk.DISABLED)
                    if not cancelled:
                        if failed:
                            messagebox.showwarning("转换完成", str(summary))
                        else:
                            messagebox.showinfo("转换完成", str(summary))
        except queue.Empty:
            pass
        self.root.after(100, self._drain_events)

    def _set_log(self, text: str) -> None:
        self.log.configure(state=tk.NORMAL)
        self.log.delete("1.0", tk.END)
        if text:
            self.log.insert(tk.END, text)
        self.log.configure(state=tk.DISABLED)

    def _append_log(self, text: str) -> None:
        self.log.configure(state=tk.NORMAL)
        self.log.insert(tk.END, text + "\n")
        self.log.see(tk.END)
        self.log.configure(state=tk.DISABLED)

    def _on_close(self) -> None:
        if self.worker and self.worker.is_alive():
            if not messagebox.askyesno("确认退出", "转换仍在进行，是否取消并退出？"):
                return
            self._cancel_conversion()
        self.root.destroy()


def main() -> None:
    root = tk.Tk()
    try:
        ttk.Style(root).theme_use("clam")
    except tk.TclError:
        pass
    GifBatchConverterApp(root)
    root.mainloop()


if __name__ == "__main__":
    main()
