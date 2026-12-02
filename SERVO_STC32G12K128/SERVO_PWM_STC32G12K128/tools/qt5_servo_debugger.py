#!/usr/bin/env python3
"""Four-channel STC32G servo board serial debugger."""

import json
import sys
import time

from PyQt5.QtCore import QTimer, Qt
from PyQt5.QtWidgets import (
    QApplication, QCheckBox, QComboBox, QGridLayout, QGroupBox, QHBoxLayout,
    QLabel, QLineEdit, QMainWindow, QMessageBox, QPlainTextEdit, QPushButton,
    QSlider, QSpinBox, QVBoxLayout, QWidget,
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
        self.pending_versions = None
        self.edit_versions = [0] * 4
        self.live_pending = {}
        self.setWindowTitle("STC32G 四路舵机调试工具")
        self.resize(850, 700)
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
        layout.addWidget(QLabel("115200 8N1，无流控。UART4 请使用 USB-TTL，TX/RX 交叉并共地。"))

        self.status = QLabel("未连接")
        layout.addWidget(self.status)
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
        self.apply_button = QPushButton("应用四路设定")
        self.apply_button.clicked.connect(self.apply_settings)
        self.disable_button = QPushButton("关闭全部输出")
        self.disable_button.clicked.connect(self.disable_all)
        for button in (self.get_button, self.apply_button, self.disable_button):
            actions.addWidget(button)
        layout.addLayout(actions)
        layout.addWidget(QLabel("注意：断开连接不会关闭 PWM；失联时请断开舵机电源。"))

        raw_group = QGroupBox("原始 JSON（自动分配并覆盖 id）")
        raw_layout = QHBoxLayout(raw_group)
        self.raw = QLineEdit('{"cmd":"get"}')
        self.raw.returnPressed.connect(self.send_raw)
        self.raw_button = QPushButton("发送")
        self.raw_button.clicked.connect(self.send_raw)
        raw_layout.addWidget(self.raw, 1)
        raw_layout.addWidget(self.raw_button)
        layout.addWidget(raw_group)
        layout.addWidget(QLabel("通信日志"))
        self.log = QPlainTextEdit()
        self.log.setReadOnly(True)
        self.log.document().setMaximumBlockCount(1000)
        layout.addWidget(self.log, 1)

    def log_line(self, text):
        self.log.appendPlainText(text)

    def refresh_ports(self):
        current = self.ports.currentText().strip()
        self.ports.clear()
        self.ports.addItems([port.device for port in list_ports.comports()])
        if current:
            self.ports.setEditText(current)

    def update_controls(self):
        connected = self.port is not None
        ready = connected and self.pending_id is None
        self.ports.setEnabled(not connected)
        self.refresh_button.setEnabled(not connected)
        self.connect_button.setText("断开" if connected else "连接")
        self.get_button.setEnabled(ready)
        self.disable_button.setEnabled(ready)
        self.raw_button.setEnabled(ready)
        self.raw.setEnabled(ready)
        self.apply_button.setEnabled(ready and self.synced)
        for box, button in zip(self.enables, self.channel_buttons):
            box.setEnabled(ready and self.synced)
            button.setEnabled(ready and self.synced)

    def toggle_connection(self):
        if self.port is not None:
            self.disconnect_port("已断开；设备可能仍在输出 PWM")
            return
        name = self.ports.currentText().strip()
        if not name:
            QMessageBox.warning(self, "连接失败", "请选择或输入串口设备。")
            return
        try:
            self.port = serial.Serial(name, 115200, timeout=0, write_timeout=1)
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
        self.read_state()

    def disconnect_port(self, reason):
        self.timer.stop()
        self.clear_live()
        port, self.port = self.port, None
        self.pending_id = None
        self.pending_kind = None
        self.synced = False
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
        self.log_line("发送 > " + data.decode("ascii"))
        self.status.setText(f"等待回复 ID {self.pending_id}")

    def apply_settings(self):
        self.clear_live()
        request = {"cmd": "set"}
        request.update({f"ch{i + 1}_us": spin.value()
                        for i, spin in enumerate(self.pulses)})
        request["enable_mask"] = sum(1 << i for i, box in enumerate(self.enables)
                                     if box.isChecked())
        self.send_request(request, "all")

    def apply_channel(self, channel):
        if not self.synced or self.last_state is None:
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
        self.clear_live()
        self.send_request({"cmd": "get"}, "read")

    def disable_all(self):
        self.clear_live()
        self.send_request({"cmd": "set", "enable_mask": 0}, "disable")

    def pulse_changed(self, channel, value):
        self.edit_versions[channel] += 1
        if self.synced and self.last_state is not None and self.last_state[1] & (1 << channel):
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
            if self.last_state[1] & (1 << channel):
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
        self.send_request(request)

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
            self.log_line(f"等待 ID {self.pending_id} 超时；设备状态未知，请重新读取。")
            self.status.setText("回复超时；设备状态未知，请重新读取")
            self.pending_id = None
            self.synced = False
            self.pending_kind = None
            self.clear_live()
            self.update_controls()

    def handle_reply(self, line):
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
            if type(reply.get("ok")) is not bool:
                raise ValueError("回复缺少有效的 ok")
            if not reply["ok"]:
                error = reply.get("error")
                if not isinstance(error, str):
                    raise ValueError("错误回复缺少 error")
                self.status.setText(f"设备拒绝请求：{error}")
                self.log_line(f"设备拒绝请求：{error}")
                self.synced = False
                self.clear_live()
            else:
                values = [reply.get(f"ch{i}_us") for i in range(1, 5)]
                mask = reply.get("enable_mask")
                if any(type(value) is not int or not MIN_PULSE <= value <= MAX_PULSE
                       for value in values) or type(mask) is not int or not 0 <= mask <= 15:
                    raise ValueError("回复中的舵机状态无效")
                kind = self.pending_kind
                for i, value in enumerate(values):
                    self.actual[i].setText(f"{value} µs / {'开' if mask & (1 << i) else '关'}")
                    if kind in ("read", "raw") and self.edit_versions[i] == self.pending_versions[i]:
                        self.pulses[i].blockSignals(True)
                        self.sliders[i].blockSignals(True)
                        self.pulses[i].setValue(value)
                        self.sliders[i].setValue(value)
                        self.pulses[i].blockSignals(False)
                        self.sliders[i].blockSignals(False)
                    if kind in ("read", "raw", "all", "disable", f"channel:{i}"):
                        self.enables[i].setChecked(bool(mask & (1 << i)))
                    if not mask & (1 << i):
                        self.live_pending.pop(i, None)
                    elif self.edit_versions[i] != self.pending_versions[i]:
                        self.live_pending[i] = self.pulses[i].value()
                self.last_state = (values, mask)
                self.synced = True
                self.status.setText(f"已同步：使能掩码 {mask}")
        except (UnicodeDecodeError, ValueError) as exc:
            self.log_line(f"回复无效：{exc}；设备状态未知，请重新读取。")
            self.status.setText("回复无效；设备状态未知，请重新读取")
            self.synced = False
            self.pending_id = None
            self.pending_kind = None
            self.clear_live()
            self.update_controls()
            return
        self.pending_id = None
        self.pending_kind = None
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
