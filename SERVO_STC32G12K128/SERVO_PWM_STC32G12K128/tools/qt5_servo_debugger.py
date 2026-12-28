#!/usr/bin/env python3
"""ONE-G STC32G expansion board debugger for USB CDC and UART4."""

import json
import sys
import time

from PyQt5.QtCore import QTimer, Qt
from PyQt5.QtGui import QColor
from PyQt5.QtWidgets import (
    QApplication, QCheckBox, QColorDialog, QComboBox, QGridLayout, QGroupBox, QHBoxLayout,
    QLabel, QLineEdit, QMainWindow, QMessageBox, QPlainTextEdit, QPushButton,
    QSlider, QSpinBox, QTabWidget, QVBoxLayout, QWidget,
)
import serial
from serial.tools import list_ports


MIN_PULSE = 500
MAX_PULSE = 2500
MAX_REQUEST = 192
MAX_RESPONSE = 512
REQUEST_TIMEOUT = 2.0
LIVE_INTERVAL_MS = 40
CHANNELS = ("CH1 / P20 / H2", "CH2 / P21 / H1",
            "CH3 / P22 / H3", "CH4 / P23 / H4")
MODES = ("定位舵机", "WS2812 灯带", "IO 输入", "360° 连续旋转")
MODE_KEYS = ("rgb_mask", "input_mask", "spin_mask")
LIGHT_KEYS = ("r", "g", "b", "count", "brightness")
LIGHT_EFFECTS = ("单色常亮", "流动彩虹", "呼吸灯")
ERROR_HINTS = {
    "wrong_mode": "当前接口模式不匹配，请重新检测并应用模式",
    "unknown_command": "固件不支持此命令，请检查 STC 版本",
    "invalid_value": "数值超出范围或多个模式占用了同一接口",
    "invalid_request": "命令字段缺失、重复或不适用",
    "frame_too_long": "请求帧过长",
}


def number(reply, key, low, high):
    value = reply.get(key)
    if type(value) is not int or not low <= value <= high:
        raise ValueError(f"回复中的 {key} 无效")
    return value


def check_echo(reply, request, keys):
    for key in keys:
        if key in request and reply.get(key) != request[key]:
            raise ValueError(f"{key} 写入未生效，要求 {request[key]}，实读 {reply.get(key)}，请检查固件版本")


def spin_box(low, high, value, suffix=""):
    box = QSpinBox()
    box.setRange(low, high)
    box.setValue(value)
    box.setSuffix(suffix)
    return box


class ServoDebugger(QMainWindow):
    def __init__(self):
        super().__init__()
        self.port = None
        self.pending_id = None
        self.deadline = 0.0
        self.next_id = 0
        self.rx_buffer = bytearray()
        self.synced = False
        self.last_state = None
        self.pending_kind = None
        self.pending_request = {}
        self.pending_versions = None
        self.edit_versions = [0] * 4
        self.live_pending = {}
        self.modes = None
        self.legacy = False
        self.spin_supported = False
        self.drive_mask = 0
        self.last_levels = None
        self.build_id = ""
        self.max_effect = 0
        self.mode_request = {}
        self.light_request = {}
        self.io_timer = QTimer(self)
        self.io_timer.timeout.connect(self.poll_inputs)
        self.setWindowTitle("ONE-G  ·  STC32G 扩展板调试工具")
        self.resize(990, 720)
        self.build_ui()
        self.timer = QTimer(self)
        self.timer.timeout.connect(self.poll_serial)
        self.live_timer = QTimer(self)
        self.live_timer.setSingleShot(True)
        self.live_timer.timeout.connect(self.flush_live)
        self.refresh_ports()
        self.update_controls()

    def build_ui(self):
        root = QWidget()
        self.setCentralWidget(root)
        layout = QVBoxLayout(root)

        connection = QHBoxLayout()
        connection.addWidget(QLabel("串口（CDC 或 UART4）"))
        self.ports = QComboBox()
        self.ports.setEditable(True)
        connection.addWidget(self.ports, 1)
        self.refresh_button = QPushButton("刷新")
        self.refresh_button.clicked.connect(self.refresh_ports)
        connection.addWidget(self.refresh_button)
        self.connect_button = QPushButton("连接")
        self.connect_button.clicked.connect(self.toggle_connection)
        connection.addWidget(self.connect_button)
        layout.addLayout(connection)
        self.firmware = QLabel("连接后自动读取固件与接口，不改变输出。")
        self.firmware.setTextFormat(Qt.PlainText)
        self.firmware.setWordWrap(True)
        self.firmware.setStyleSheet("font-weight: bold;")
        self.firmware.setTextInteractionFlags(Qt.TextSelectableByMouse)
        layout.addWidget(self.firmware)
        self.scan_button = QPushButton("重新检测")
        self.scan_button.clicked.connect(self.read_board)
        connection.addWidget(self.scan_button)
        self.status = QLabel("未连接")
        self.status.setTextFormat(Qt.PlainText)
        self.status.setWordWrap(True)
        layout.addWidget(self.status)
        self.tabs = QTabWidget()
        self.tabs.setStyleSheet("QTabBar::tab { padding: 6px 15px; } QTabBar::tab:selected { font-weight: bold; }")
        layout.addWidget(self.tabs)
        self.build_ports_tab()
        self.build_lights_tab()
        self.build_pwm_tab()
        self.tabs.currentChanged.connect(lambda _: self.io_auto.setChecked(False))

        raw_group = QGroupBox("原始 JSON（自动分配 id）")
        raw_layout = QHBoxLayout(raw_group)
        self.raw = QLineEdit('{"cmd":"get"}')
        self.raw.returnPressed.connect(self.send_raw)
        self.raw_button = QPushButton("发送")
        self.raw_button.clicked.connect(self.send_raw)
        raw_layout.addWidget(self.raw, 1)
        raw_layout.addWidget(self.raw_button)
        layout.addWidget(raw_group)
        log_bar = QHBoxLayout()
        log_bar.addWidget(QLabel("通信日志   ·   115200 8N1，无流控   ·   UART4 请交叉连接 TX / RX 并共地"), 1)
        self.log = QPlainTextEdit()
        self.log.setLineWrapMode(QPlainTextEdit.NoWrap)
        self.log.setReadOnly(True)
        self.log.document().setMaximumBlockCount(1000)
        for label, action in (("复制日志", lambda: QApplication.clipboard().setText(self.log.toPlainText())),
                              ("清空", self.log.clear)):
            button = QPushButton(label)
            button.clicked.connect(action)
            log_bar.addWidget(button)
        layout.addLayout(log_bar)
        layout.addWidget(self.log, 1)

    def build_ports_tab(self):
        page = QWidget()
        self.tabs.addTab(page, "接口与 IO 测试")
        layout = QVBoxLayout(page)
        grid = QGridLayout()
        grid.setHorizontalSpacing(14)
        layout.addLayout(grid)
        self.mode_boxes, self.neutrals, self.mode_labels, self.level_labels = [], [], [], []
        for column, title in enumerate(("通道 / 引脚 / 接头", "设备实读", "准备设置", "360° 停转点", "输入电平 · 对地开关")):
            grid.addWidget(QLabel(title), 0, column)
        for i, name in enumerate(CHANNELS):
            mode = QComboBox()
            mode.addItems(MODES)
            mode.currentIndexChanged.connect(self.update_controls)
            neutral = spin_box(1300, 1700, 1500, " µs")
            neutral.valueChanged.connect(self.update_controls)
            actual = QLabel("未读取")
            level = QLabel("—")
            for col, widget in enumerate((QLabel(name), actual, mode, neutral, level)):
                grid.addWidget(widget, i + 1, col)
            self.mode_boxes.append(mode)
            self.neutrals.append(neutral)
            self.mode_labels.append(actual)
            self.level_labels.append(level)
        grid.setColumnStretch(2, 1)
        grid.setColumnStretch(4, 1)
        actions = QHBoxLayout()
        self.mode_apply = QPushButton("应用临时模式")
        self.mode_apply.setToolTip("只更改扩展板当前通电期间的模式。重新检测可放弃未应用的更改。")
        self.mode_apply.clicked.connect(self.apply_modes)
        self.io_read = QPushButton("读取电平")
        self.io_read.clicked.connect(self.read_inputs)
        self.io_auto = QCheckBox("连续读取")
        self.io_auto.toggled.connect(self.watch_inputs)
        self.io_interval = QComboBox()
        for ms in (100, 250, 500, 1000):
            self.io_interval.addItem(f"{ms} ms", ms)
        self.io_interval.setCurrentIndex(1)
        self.io_interval.currentIndexChanged.connect(lambda: self.io_timer.setInterval(self.io_interval.currentData()))
        self.sample_label = QLabel("请先将要测试的通道设为 IO 输入")
        actions.addWidget(self.mode_apply)
        actions.addSpacing(15)
        actions.addWidget(self.io_read)
        actions.addWidget(self.io_auto)
        actions.addWidget(self.io_interval)
        actions.addWidget(self.sample_label, 1)
        layout.addLayout(actions)
        layout.addWidget(QLabel("先断电拔下要换模式的外设，再空载配置。STC 重启会清除临时设置，主控可重新下发网页配置。"))
        layout.addWidget(QLabel("开关接信号脚与 GND。高电平 1 表示断开，低电平 0 表示按下。连续采样可能漏掉短脉冲。"))

    def build_lights_tab(self):
        page = QWidget()
        self.tabs.addTab(page, "WS2812 灯光")
        layout = QVBoxLayout(page)
        grid = QGridLayout()
        layout.addLayout(grid)
        self.lights, self.swatches, self.light_buttons, self.light_labels, self.effects = [], [], [], [], []
        for column, title in enumerate(("通道 / 灯效", "选色", "红 R", "绿 G", "蓝 B", "灯珠数", "最高亮度", "整串操作")):
            grid.addWidget(QLabel(title), 0, column)
        for i, name in enumerate(CHANNELS):
            row = 2 * i + 1
            grid.addWidget(QLabel(name), row, 0)
            swatch = QPushButton()
            swatch.setAccessibleName(f"CH{i + 1} 选择颜色")
            swatch.clicked.connect(lambda _, ch=i: self.pick_color(ch))
            grid.addWidget(swatch, row, 1)
            self.swatches.append(swatch)
            fields = dict(r=spin_box(0, 255, 255), g=spin_box(0, 255, 0), b=spin_box(0, 255, 0),
                          count=spin_box(1, 60, 60), brightness=spin_box(0, 100, 5, "%"))
            self.lights.append(fields)
            for col, (key, box) in enumerate(fields.items(), 2):
                grid.addWidget(box, row, col)
                if key in ("r", "g", "b"):
                    box.valueChanged.connect(lambda _, ch=i: self.paint_color(ch))
            self.paint_color(i)
            actions = QHBoxLayout()
            buttons = {}
            for action, label in (("on", "试灯"), ("off", "关灯"), ("read", "读取")):
                button = QPushButton(label)
                button.clicked.connect(lambda _, ch=i, op=action: self.light_action(ch, op))
                actions.addWidget(button)
                buttons[action] = button
            self.light_buttons.append(buttons)
            grid.addLayout(actions, row, 7)
            effect = QComboBox()
            effect.addItems(LIGHT_EFFECTS)
            effect.setAccessibleName(f"CH{i + 1} 灯光模式")
            effect.setToolTip("流动彩虹自动生成多种颜色。呼吸灯按所选颜色渐亮、渐暗。动态灯效需要 STC car3 或更新版。")
            effect.currentIndexChanged.connect(self.update_controls)
            self.effects.append(effect)
            grid.addWidget(effect, row + 1, 0)
            self.light_labels.append(QLabel("请先将本路设成 WS2812 灯带"))
            grid.addWidget(self.light_labels[-1], row + 1, 1, 1, 7)
        layout.addWidget(QLabel("流动彩虹自动配色。呼吸灯按所选颜色渐亮渐暗。亮度 0 关灯。读取的是设定值，实际发光请现场确认。"))

    def color(self, i):
        return QColor(*(self.lights[i][key].value() for key in ("r", "g", "b")))

    def paint_color(self, i):
        color = self.color(i)
        swatch = self.swatches[i]
        swatch.setText(color.name().upper())
        text = "#111" if color.lightness() > 140 or color.green() > 170 else "#fff"
        swatch.setStyleSheet(f"background-color: {color.name()}; color: {text}; padding: 4px 8px;")

    def pick_color(self, i):
        color = QColorDialog.getColor(self.color(i), self, f"CH{i + 1} 灯光颜色")
        if color.isValid():
            for key, value in zip(("r", "g", "b"), color.getRgb()):
                self.lights[i][key].setValue(value)

    def build_pwm_tab(self):
        page = QWidget()
        self.tabs.addTab(page, "定位舵机")
        layout = QVBoxLayout(page)
        group = QGroupBox("通道设定（已使能通道的脉宽实时生效）")
        grid = QGridLayout(group)
        for column, title in enumerate(("通道", "脉宽滑块", "脉宽 (µs)", "使能", "单路", "设备状态")):
            grid.addWidget(QLabel(title), 0, column)
        self.sliders = []
        self.pulses = []
        self.enables = []
        self.channel_buttons = []
        self.actual = []
        for index, name in enumerate(CHANNELS):
            slider = QSlider(Qt.Horizontal)
            slider.setRange(MIN_PULSE, MAX_PULSE)
            spin = QSpinBox()
            spin.setRange(MIN_PULSE, MAX_PULSE)
            spin.setValue(1500)
            slider.setValue(1500)
            slider.valueChanged.connect(spin.setValue)
            spin.valueChanged.connect(slider.setValue)
            spin.valueChanged.connect(lambda value, channel=index: self.pulse_changed(channel, value))
            enabled = QCheckBox("输出")
            button = QPushButton("应用本路")
            button.clicked.connect(lambda _checked=False, channel=index: self.apply_channel(channel))
            actual = QLabel("未读取")
            grid.addWidget(QLabel(name), index + 1, 0)
            grid.addWidget(slider, index + 1, 1)
            grid.addWidget(spin, index + 1, 2)
            grid.addWidget(enabled, index + 1, 3)
            grid.addWidget(button, index + 1, 4)
            grid.addWidget(actual, index + 1, 5)
            self.sliders.append(slider)
            self.pulses.append(spin)
            self.enables.append(enabled)
            self.channel_buttons.append(button)
            self.actual.append(actual)
        layout.addWidget(group)

        actions = QHBoxLayout()
        self.get_button = QPushButton("读取状态")
        self.get_button.clicked.connect(self.read_state)
        self.apply_button = QPushButton("应用定位通道")
        self.apply_button.clicked.connect(self.apply_settings)
        self.disable_button = QPushButton("关闭全部定位 PWM")
        self.disable_button.clicked.connect(self.disable_all)
        for button in (self.get_button, self.apply_button, self.disable_button):
            actions.addWidget(button)
        layout.addLayout(actions)
        layout.addWidget(QLabel("定位 PWM 只作用于定位舵机。断开串口后输出可能保持，失联时请断开舵机电源。"))

    def log_line(self, text):
        self.log.appendPlainText(text)

    def refresh_ports(self):
        current = self.ports.currentText().strip()
        self.ports.clear()
        found = sorted(list_ports.comports(), key=lambda p: (p.vid, p.pid) != (0x34bf, 0xff02))
        for port in found:
            self.ports.addItem(port.device)
            self.ports.setItemData(self.ports.count() - 1, port.description, Qt.ToolTipRole)
        if current and self.ports.findText(current) != -1:
            self.ports.setCurrentText(current)
        elif current and not found:
            self.ports.setEditText(current)

    def is_servo(self, i):
        return self.legacy or (self.modes is not None and self.modes[i] == 0)

    def update_controls(self):
        connected = self.port is not None
        ready = connected and self.pending_id is None
        has_modes = self.modes is not None
        pwm = ready and self.synced
        self.ports.setEnabled(not connected)
        self.refresh_button.setEnabled(not connected)
        self.connect_button.setText("断开" if connected else "连接")
        for action in (self.scan_button, self.get_button, self.disable_button, self.raw_button, self.raw):
            action.setEnabled(ready)
        self.apply_button.setEnabled(pwm and any(self.is_servo(i) for i in range(4)))
        self.mode_apply.setEnabled(pwm and has_modes and not self.io_auto.isChecked() and not self.drive_mask)
        self.io_read.setEnabled(ready and has_modes and 2 in self.modes)
        self.io_auto.setEnabled(has_modes and 2 in self.modes and (ready or self.io_auto.isChecked()))
        self.io_interval.setEnabled(self.io_auto.isEnabled())
        for i in range(4):
            positional = self.is_servo(i)
            for box in (self.enables[i], self.channel_buttons[i]):
                box.setEnabled(pwm and positional)
            # Continue accepting slider edits while a previous edit is in flight.
            for box in (self.sliders[i], self.pulses[i]):
                box.setEnabled(connected and self.synced and positional)
            mode = self.mode_boxes[i]
            mode.setEnabled(pwm and has_modes and not self.io_auto.isChecked())
            mode.model().item(3).setEnabled(self.spin_supported)
            self.neutrals[i].setEnabled(mode.isEnabled() and mode.currentIndex() == 3)
            light = ready and has_modes and self.modes[i] == 1
            self.effects[i].setEnabled(light and self.max_effect >= 2)
            selectable = light and self.effects[i].currentIndex() != 1
            self.swatches[i].setEnabled(selectable)
            for key, box in self.lights[i].items():
                box.setEnabled(selectable if key in ("r", "g", "b") else light)
            for item in self.light_buttons[i].values():
                item.setEnabled(light)

    def reset_ports(self):
        self.io_auto.setChecked(False)
        self.legacy = False
        self.spin_supported = False
        self.max_effect = 0
        self.modes = None
        self.last_levels = None
        self.drive_mask = 0
        self.mode_request = {}
        self.light_request = {}
        self.sample_label.setText("请先将要测试的通道设为 IO 输入")
        for i in range(4):
            self.actual[i].setText("未读取")
            self.mode_labels[i].setText("未读取")
            self.level_labels[i].setText("—")
            self.level_labels[i].setStyleSheet("")
            self.light_labels[i].setText("未读取")
            self.effects[i].setCurrentIndex(0)
            self.neutrals[i].setValue(1500)
            self.mode_boxes[i].setCurrentIndex(0)

    def read_board(self):
        self.clear_live()
        self.synced = False
        self.last_state = None
        self.build_id = ""
        self.reset_ports()
        self.firmware.setText("正在读取 STC 固件与通道状态…")
        self.send_request({"cmd": "info"}, "probe")

    def read_inputs(self):
        self.send_request({"cmd": "ports_get"}, "inputs")

    def watch_inputs(self, active):
        if active:
            self.io_timer.start(self.io_interval.currentData())
            self.poll_inputs()
        else:
            self.io_timer.stop()
        self.update_controls()

    def poll_inputs(self):
        if (self.port is not None and self.pending_id is None and self.modes
                and 2 in self.modes and self.io_auto.isChecked() and not self.live_pending):
            self.send_request({"cmd": "ports_get"}, "monitor")

    def apply_modes(self):
        if not self.synced or self.modes is None or self.pending_id is not None or self.drive_mask:
            return
        new = tuple(box.currentIndex() for box in self.mode_boxes)
        request = {"cmd": "ports_set", "rgb_mask": 0, "input_mask": 0}
        changes = []
        for i, mode in enumerate(new):
            if mode:
                key = MODE_KEYS[mode - 1]
                request[key] = request.get(key, 0) | (1 << i)
            changed = mode != self.modes[i]
            if mode == 3:
                neutral = self.neutrals[i].value()
                request[f"ch{i+1}_us"] = neutral
                changed |= self.last_state[0][i] != neutral
            if changed:
                changes.append(f"{CHANNELS[i]}  →  {MODES[mode]}" + (f"  {neutral} µs" if mode == 3 else ""))
        if not changes:
            self.status.setText("设置与设备一致，无需写入。")
            return
        text = "\n".join(changes) + ("\n\n确认已停车，待切换接口空载或已正确接线。切换前请先关灯，"
                                       "勿将接地开关切为输出。\n模式只在本次通电期间有效，继续应用？")
        if QMessageBox.question(self, "确认切换接口", text, QMessageBox.Yes | QMessageBox.No,
                                QMessageBox.No) != QMessageBox.Yes:
            return
        self.clear_live()
        self.mode_request = request
        # A concurrent ESP32 can also reassign pins. Recheck before a board-wide write.
        self.send_request({"cmd": "ports_get"}, "before_modes")

    def light_action(self, i, action):
        if not self.modes or self.modes[i] != 1 or self.pending_id is not None:
            return
        if action == "read":
            self.send_request({"cmd": "rgb_get", "channel": i + 1}, "light_read")
            return
        request = {"cmd": "rgb_set", "channel": i + 1}
        if action == "off":
            request["brightness"] = 0
        else:
            request.update({key: box.value() for key, box in self.lights[i].items()})
            if self.max_effect >= 2:
                request["effect"] = self.effects[i].currentIndex()
        self.light_request = request
        self.send_request(request, "light_write")

    def toggle_connection(self):
        if self.port is not None:
            self.disconnect_port("已断开，设备可能仍在输出 PWM 或保持灯光")
            return
        name = self.ports.currentText().strip()
        if not name:
            QMessageBox.warning(self, "连接失败", "请选择或输入串口设备。")
            return
        try:
            self.port = serial.Serial(name, 115200, timeout=0, write_timeout=1, exclusive=True)
        except (serial.SerialException, OSError, ValueError) as exc:
            QMessageBox.warning(self, "连接失败", str(exc))
            return
        self.rx_buffer.clear()
        self.synced = False
        self.last_state = None
        self.status.setText(f"已连接 {name}，正在读取状态")
        self.log_line(f"已连接 {name}")
        self.timer.start(20)
        self.update_controls()
        self.read_board()

    def disconnect_port(self, reason):
        self.timer.stop()
        self.clear_live()
        port, self.port = self.port, None
        self.pending_id = None
        self.pending_kind = None
        self.synced = False
        self.reset_ports()
        self.firmware.setText("未连接")
        self.rx_buffer.clear()
        if port is not None:
            try:
                port.close()
            except (serial.SerialException, OSError) as exc:
                reason += f"；关闭串口失败：{exc}"
        self.status.setText(reason)
        self.log_line(reason)
        self.update_controls()

    def clear_live(self):
        self.live_timer.stop()
        self.live_pending.clear()

    def send_request(self, request, kind="raw"):
        if self.port is None or self.pending_id is not None:
            self.log_line("无法发送：未连接或正在等待上一条回复。")
            return
        request = dict(request)
        self.next_id = (self.next_id + 1) & 0xFFFF
        request["id"] = self.next_id
        data = json.dumps(request, ensure_ascii=True, separators=(",", ":")).encode("ascii")
        if len(data) > MAX_REQUEST:
            self.log_line(f"发送失败：JSON 正文超过 {MAX_REQUEST} 字节。")
            return
        self.pending_id = self.next_id
        self.pending_kind = kind
        self.pending_request = request
        self.pending_versions = self.edit_versions.copy()
        self.deadline = time.monotonic() + REQUEST_TIMEOUT
        self.update_controls()
        try:
            count = self.port.write(data + b"\n")
            if count != len(data) + 1:
                raise serial.SerialException(f"发送不完整：{count}/{len(data) + 1} 字节")
        except (serial.SerialException, OSError, ValueError) as exc:
            self.disconnect_port(f"发送失败：{exc}；设备状态未知")
            return
        if kind != "monitor":
            self.log_line("发送 > " + data.decode("ascii"))
            self.status.setText(f"等待回复 ID {self.pending_id}")

    def apply_settings(self):
        if not self.synced:
            return
        self.clear_live()
        request = {"cmd": "set"}
        request.update({f"ch{i + 1}_us": spin.value()
                        for i, spin in enumerate(self.pulses) if self.is_servo(i)})
        request["enable_mask"] = sum(1 << i for i, box in enumerate(self.enables)
                                     if self.is_servo(i) and box.isChecked())
        self.send_request(request, "all")

    def apply_channel(self, channel):
        if not self.synced or self.last_state is None or not self.is_servo(channel):
            return
        self.live_pending.pop(channel, None)
        mask = self.last_state[1]
        if self.enables[channel].isChecked():
            mask |= 1 << channel
            request = {"cmd": "set", f"ch{channel + 1}_us": self.pulses[channel].value(),
                       "enable_mask": mask}
        else:
            mask &= ~(1 << channel)
            request = {"cmd": "set", "enable_mask": mask}
        self.send_request(request, f"channel:{channel}")

    def read_state(self):
        if self.modes is None and not self.legacy:
            self.read_board()
            return
        self.clear_live()
        self.send_request({"cmd": "get"}, "read")

    def disable_all(self):
        self.clear_live()
        self.send_request({"cmd": "set", "enable_mask": 0}, "disable")

    def pulse_changed(self, channel, value):
        self.edit_versions[channel] += 1
        if self.synced and self.is_servo(channel) and self.last_state is not None and self.last_state[1] & (1 << channel):
            self.live_pending[channel] = value
            self.live_timer.start(LIVE_INTERVAL_MS)

    def flush_live(self):
        if not self.synced or self.last_state is None or self.port is None:
            self.clear_live()
            return
        if self.pending_id is not None:
            return
        while self.live_pending:
            channel = next(iter(self.live_pending))
            value = self.live_pending.pop(channel)
            if self.is_servo(channel) and self.last_state[1] & (1 << channel):
                self.send_request({"cmd": "set", f"ch{channel + 1}_us": value}, "live")
                return

    def send_raw(self):
        try:
            request = json.loads(self.raw.text())
            if not isinstance(request, dict):
                raise ValueError("JSON 必须是对象")
        except (ValueError, json.JSONDecodeError) as exc:
            self.log_line(f"JSON 格式错误：{exc}")
            return
        self.clear_live()
        self.io_auto.setChecked(False)
        command = request.get("cmd")
        self.send_request(request, command if command in ("ports_get", "ports_set", "rgb_get", "rgb_set", "info") else "raw")

    def poll_serial(self):
        if self.port is None:
            return
        try:
            data = self.port.read(min(self.port.in_waiting, MAX_RESPONSE + 1))
        except (serial.SerialException, OSError, ValueError) as exc:
            self.disconnect_port(f"接收失败：{exc}；设备状态未知")
            return
        self.rx_buffer.extend(data)
        while b"\n" in self.rx_buffer:
            line, _, remaining = self.rx_buffer.partition(b"\n")
            self.rx_buffer = bytearray(remaining)
            if len(line) > MAX_RESPONSE:
                self.disconnect_port("接收帧过长；设备状态未知")
                return
            self.handle_reply(line.rstrip(b"\r"))
        if len(self.rx_buffer) > MAX_RESPONSE:
            self.disconnect_port("接收帧过长；设备状态未知")
            return
        if self.pending_id is not None and time.monotonic() >= self.deadline:
            self.fail_request(f"等待 ID {self.pending_id} 回复超时，请检查连接并重新检测")

    def fail_request(self, message):
        self.log_line(message)
        self.status.setText(message)
        self.synced = False
        self.pending_id = None
        self.pending_kind = None
        self.clear_live()
        self.reset_ports()
        if not self.build_id and not self.legacy:
            self.firmware.setText("未确认固件版本")
        self.update_controls()

    def show_info(self, reply):
        if reply.get("app") != "ONE-G-STC32G12K128" or not isinstance(reply.get("build"), str) or not reply["build"]:
            raise ValueError("固件标识无效")
        self.build_id = reply["build"]
        self.max_effect = number(reply, "max_effect", 0, 255) if "max_effect" in reply else 0
        text = f"{reply['app']}   ·   {self.build_id}"
        if self.build_id == "20261228-car1":
            text += "   ·   已知模式和灯光写入异常，请升级到 car3 或更新版"
        elif self.max_effect < 2:
            text += "   ·   仅支持常亮，流动彩虹和呼吸灯需 car3 或更新版"
        self.firmware.setText(text)
        self.status.setText("已读取固件版本")
        if self.pending_kind == "probe":
            return {"cmd": "ports_get"}, "scan"

    def show_light(self, reply):
        channel = number(reply, "channel", 1, 4)
        i = channel - 1
        color = tuple(number(reply, key, 0, 255) for key in ("r", "g", "b"))
        count = number(reply, "count", 1, 60)
        brightness = number(reply, "brightness", 0, 100)
        effect = number(reply, "effect", 0, len(LIGHT_EFFECTS) - 1) if self.max_effect >= 2 or "effect" in reply else 0
        check_echo(reply, self.pending_request, ("channel", "effect", *LIGHT_KEYS))
        if self.pending_kind == "light_write":
            self.light_labels[i].setText("STC 已应答，正在独立回读…")
            return {"cmd": "rgb_get", "channel": channel}, "light_verify"
        if self.pending_kind == "light_verify":
            check_echo(reply, self.light_request, ("channel", "effect", *LIGHT_KEYS))
        if self.pending_kind == "light_read":
            self.effects[i].setCurrentIndex(effect)
            for key, box in self.lights[i].items():
                box.setValue(reply[key])
        colors = "" if effect == 1 else f"RGB {color}，"
        text = f"CH{channel} 灯带实读   {count} 颗，{LIGHT_EFFECTS[effect]}，{colors}亮度 {brightness}%"
        self.light_labels[i].setText(text)
        self.status.setText(text)

    def show_ports(self, reply):
        kind = self.pending_kind
        writing = self.pending_request["cmd"] == "ports_set"
        rgb = number(reply, "rgb_mask", 0, 15)
        inputs = number(reply, "input_mask", 0, 15)
        enabled = number(reply, "enable_mask", 0, 15)
        spin = number(reply, "spin_mask", 0, 15) if "spin_mask" in reply else 0
        if rgb & inputs or spin & (rgb | inputs) or enabled & (rgb | inputs | spin):
            raise ValueError("回复中的接口模式冲突")
        levels = None if writing else number(reply, "levels", 0, 15)
        if levels is not None and levels & ~inputs:
            raise ValueError("非输入接口出现电平数据")
        if writing or kind == "verify_modes":
            request = self.pending_request if writing else self.mode_request
            check_echo(reply, request, MODE_KEYS)
            if spin != request.get("spin_mask", 0):
                raise ValueError("360° 模式与要求不一致")
        modes = tuple(1 if rgb & (1 << i) else 2 if inputs & (1 << i)
                      else 3 if spin & (1 << i) else 0 for i in range(4))
        changed = self.modes != modes
        pwm_changed = self.last_state is not None and self.last_state[1] != enabled
        if kind == "before_modes":
            if changed or pwm_changed:
                raise ValueError("其他控制端修改了通道，本次未写入，请重新检测")
            return {"cmd": "get"}, "before_pwm"
        self.legacy = False
        self.spin_supported = "spin_mask" in reply
        self.modes = modes
        if levels != self.last_levels or changed:
            self.log_line("接口实读  " + "  ·  ".join(
                f"CH{i + 1} " + (("高 1" if levels & (1 << i) else "低 0")
                                 if mode == 2 and levels is not None else MODES[mode])
                for i, mode in enumerate(modes)))
        self.last_levels = levels
        messages = []
        for i, mode in enumerate(modes):
            if changed or writing or kind in ("verify_modes", "scan"):
                self.mode_boxes[i].setCurrentIndex(mode)
                self.light_labels[i].setText("可试灯或读取设定" if mode == 1 else f"当前为{MODES[mode]}")
            self.mode_labels[i].setText(MODES[mode])
            level = "—"
            value = MODES[mode]
            if mode == 2 and levels is not None:
                high = bool(levels & (1 << i))
                level = "高 1  ·  断开" if high else "低 0  ·  按下"
                value = "高" if high else "低"
            self.level_labels[i].setText(level)
            if level == "—":
                self.level_labels[i].setStyleSheet("")
            else:
                colors = "color: #064f39; background: #daf6e7;" if high else "color: #653100; background: #ffebcf;"
                self.level_labels[i].setStyleSheet(colors + " padding: 3px 6px; border-radius: 4px; font-weight: bold;")
            messages.append(f"CH{i+1} {value}")
        if levels is not None:
            self.sample_label.setText("最近采样  " + time.strftime("%H:%M:%S") if inputs
                                      else "请先将要测试的通道设为 IO 输入")
        if changed or writing or pwm_changed:
            self.synced = False
            self.clear_live()
            self.io_auto.setChecked(False)
            messages.append("请重新读取舵机状态")
        self.status.setText(" · ".join(messages))
        if kind == "write_modes":
            return {"cmd": "ports_get"}, "verify_modes"
        if kind in ("scan", "verify_modes"):
            return {"cmd": "get"}, "confirm_modes" if kind == "verify_modes" else "read"
        if kind in ("inputs", "monitor") and (changed or pwm_changed):
            return {"cmd": "get"}, "read"

    def show_servo(self, reply):
        values = [number(reply, f"ch{i}_us", MIN_PULSE, MAX_PULSE) for i in range(1, 5)]
        mask = number(reply, "enable_mask", 0, 15)
        driving = number(reply, "drive_mask", 0, 15) if "drive_mask" in reply else 0
        kind = self.pending_kind
        if self.modes is not None:
            for i, mode in enumerate(self.modes):
                if (mode != 0 and mask & (1 << i)) or (mode != 3 and driving & (1 << i)):
                    raise ValueError("使能状态与接口模式不一致，请重新检测")
                if mode == 3 and ("drive_mask" not in reply or
                                  (not driving & (1 << i) and not 1300 <= values[i] <= 1700)):
                    raise ValueError("未获得有效的 360° 停转点")
        if kind == "before_pwm":
            if driving or self.last_state != (values, mask):
                raise ValueError("舵机正在转动或设定已变化，本次未写入，请停车并重新检测")
            return self.mode_request, "write_modes"
        if kind == "confirm_modes":
            check_echo(reply, self.mode_request, (f"ch{i}_us" for i in range(1, 5)))
        if self.pending_request.get("cmd") == "set":
            check_echo(reply, self.pending_request, ["enable_mask"] + [f"ch{i}_us" for i in range(1, 5)])
        for i, value in enumerate(values):
            if not self.is_servo(i):
                self.enables[i].setChecked(False)
                self.live_pending.pop(i, None)
                if self.modes is not None:
                    self.actual[i].setText(MODES[self.modes[i]])
                    if self.modes[i] == 3 and not driving & (1 << i):
                        self.neutrals[i].setValue(value)
                continue
            self.actual[i].setText(f"{value} µs / {'开' if mask & (1 << i) else '关'}")
            if kind in ("read", "confirm_modes", "raw") and self.edit_versions[i] == self.pending_versions[i]:
                for widget in (self.pulses[i], self.sliders[i]):
                    widget.blockSignals(True)
                    widget.setValue(value)
                    widget.blockSignals(False)
            if kind in ("read", "confirm_modes", "raw", "all", "disable", f"channel:{i}"):
                self.enables[i].setChecked(bool(mask & (1 << i)))
            if not mask & (1 << i):
                self.live_pending.pop(i, None)
            elif self.edit_versions[i] != self.pending_versions[i]:
                self.live_pending[i] = self.pulses[i].value()
        self.last_state = (values, mask)
        self.drive_mask = driving
        self.synced = True
        status = "临时模式已回读确认" if kind == "confirm_modes" else "已同步"
        self.status.setText(f"{status}   ·   定位 PWM 使能掩码 {mask}" +
                            (f"   ·   正在旋转，掩码 {driving}，停车后请重新检测" if driving else ""))

    def dispatch_reply(self, reply):
        kind = self.pending_kind
        command = self.pending_request.get("cmd")
        if type(reply.get("ok")) is not bool:
            raise ValueError("回复缺少有效的 ok")
        if not reply["ok"]:
            error = reply.get("error")
            if not isinstance(error, str):
                raise ValueError("错误回复缺少 error")
            if error == "unknown_command" and kind == "probe":
                self.firmware.setText("固件不支持版本查询，正在检测接口能力…")
                return {"cmd": "ports_get"}, "scan"
            if error == "unknown_command" and kind == "scan":
                self.legacy = True
                self.firmware.setText("旧版舵机固件，仅支持定位 PWM。灯光和 IO 需要新版 STC。")
                for label in self.mode_labels:
                    label.setText("旧版舵机")
                return {"cmd": "get"}, "read"
            raise ValueError(f"{error}  ·  {ERROR_HINTS.get(error, '设备拒绝请求')}")
        if command == "info":
            return self.show_info(reply)
        if command in ("ports_get", "ports_set"):
            if kind == "scan" and not self.build_id:
                self.firmware.setText("固件支持扩展接口，未提供版本号")
            return self.show_ports(reply)
        if command in ("rgb_get", "rgb_set"):
            return self.show_light(reply)
        return self.show_servo(reply)

    def handle_reply(self, line):
        if self.pending_kind != "monitor":
            self.log_line("接收 < " + line.decode("ascii", errors="backslashreplace"))
        try:
            reply = json.loads(line.decode("ascii"))
            if not isinstance(reply, dict):
                raise ValueError("回复不是 JSON 对象")
            reply_id = reply.get("id")
            if type(reply_id) is not int:
                raise ValueError("回复 ID 无效")
            if reply_id != self.pending_id:
                self.log_line(f"忽略非当前请求的回复 ID {reply_id}。")
                return
            follow_up = self.dispatch_reply(reply)
        except (UnicodeDecodeError, ValueError) as exc:
            self.fail_request(f"回复无效或设备拒绝请求，{exc}。请重新检测。")
            return
        self.pending_id = None
        self.pending_kind = None
        if follow_up:
            self.send_request(*follow_up)
            return
        self.update_controls()
        if self.live_pending:
            self.live_timer.start(LIVE_INTERVAL_MS)

    def closeEvent(self, event):
        if self.port is not None:
            self.disconnect_port("窗口已关闭；设备可能仍在输出 PWM")
        event.accept()


def main():
    app = QApplication(sys.argv)
    window = ServoDebugger()
    window.show()
    return app.exec_()


if __name__ == "__main__":
    sys.exit(main())
