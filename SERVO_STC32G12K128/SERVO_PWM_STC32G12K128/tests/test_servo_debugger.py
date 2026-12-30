import importlib.util
import json
import os
from pathlib import Path
import unittest
from unittest.mock import patch

if os.name != "nt":
    os.environ.setdefault("QT_QPA_PLATFORM", "offscreen")
from PyQt5.QtWidgets import QApplication
from PyQt5.QtTest import QTest

TOOL = Path(__file__).resolve().parents[1] / "tools" / "qt5_servo_debugger.py"
spec = importlib.util.spec_from_file_location("servo_debugger", TOOL)
debugger = importlib.util.module_from_spec(spec)
spec.loader.exec_module(debugger)


class FakeSerial:
    def __init__(self):
        self.rx = bytearray()
        self.writes = []
        self.closed = False

    @property
    def in_waiting(self):
        return len(self.rx)

    def read(self, size):
        data = bytes(self.rx[:size])
        del self.rx[:size]
        return data

    def write(self, data):
        self.writes.append(data)
        return len(data)

    def close(self):
        self.closed = True


class ServoDebuggerTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.app = QApplication.instance() or QApplication([])

    def setUp(self):
        self.window = debugger.ServoDebugger()
        self.serial = FakeSerial()
        self.window.ports.setEditText("/dev/test")
        with patch.object(debugger.serial, "Serial", return_value=self.serial) as factory:
            self.window.toggle_connection()
        factory.assert_called_once_with("/dev/test", 115200, timeout=0, write_timeout=1, exclusive=True)
        self.assertEqual(self.request(), {"cmd": "info", "id": 1})
        self.respond(app="ONE-G-STC32G12K128", build="20261228-car2")
        self.assertEqual(self.request(), {"cmd": "ports_get", "id": 2})
        self.ports(enable_mask=5)

    def respond(self, **data):
        message = {"id": self.request()["id"], "ok": True, **data}
        self.serial.rx.extend(json.dumps(message).encode() + b"\n")
        self.window.poll_serial()

    def ports(self, rgb_mask=0, input_mask=0, spin_mask=0, enable_mask=0, levels=0):
        data = dict(rgb_mask=rgb_mask, input_mask=input_mask, spin_mask=spin_mask, enable_mask=enable_mask)
        if self.request()["cmd"] == "ports_get":
            data["levels"] = levels
        self.respond(**data)

    def pwm(self, **state):
        self.serial.rx.extend(self.reply(**state))
        self.window.poll_serial()

    def tearDown(self):
        self.window.close()

    def request(self):
        return json.loads(self.serial.writes[-1])

    def reply(self, **overrides):
        message = {"id": self.request()["id"], "ok": True, "ch1_us": 1500,
                   "ch2_us": 1501, "ch3_us": 1502, "ch4_us": 1503,
                   "enable_mask": 5}
        message.update(overrides)
        return json.dumps(message).encode() + b"\n"

    def test_fragmented_reply_and_manual_apply(self):
        self.assertEqual(self.request(), {"cmd": "get", "id": 3})
        self.assertFalse(self.window.apply_button.isEnabled())
        reply = self.reply()
        self.serial.rx.extend(reply[:10])
        self.window.poll_serial()
        self.assertIsNotNone(self.window.pending_id)
        self.serial.rx.extend(reply[10:])
        self.window.poll_serial()
        self.assertTrue(self.window.apply_button.isEnabled())
        self.assertEqual([spin.value() for spin in self.window.pulses], [1500, 1501, 1502, 1503])
        self.window.sliders[0].setValue(1200)
        self.window.enables[1].setChecked(True)
        self.assertEqual(len(self.serial.writes), 3)
        self.window.apply_button.click()
        self.assertEqual(self.request(), {"cmd": "set", "id": 4, "ch1_us": 1200,
                                         "ch2_us": 1501, "ch3_us": 1502,
                                         "ch4_us": 1503, "enable_mask": 7})
        self.assertFalse(self.window.apply_button.isEnabled())
        self.serial.rx.extend(self.reply(ch1_us=1200, enable_mask=7))
        self.window.poll_serial()
        self.window.disable_button.click()
        self.assertEqual(self.request(), {"cmd": "set", "id": 5, "enable_mask": 0})

    def test_single_channel_enable_and_live_coalescing(self):
        self.serial.rx.extend(self.reply(enable_mask=0))
        self.window.poll_serial()
        self.window.pulses[1].setValue(1200)
        self.window.flush_live()
        self.assertEqual(len(self.serial.writes), 3)
        self.window.enables[1].setChecked(True)
        self.window.channel_buttons[1].click()
        self.assertEqual(self.request(), {"id": 4, "cmd": "set", "ch2_us": 1200, "enable_mask": 2})
        self.window.pulses[1].setValue(1300)
        self.serial.rx.extend(self.reply(ch2_us=1200, enable_mask=2))
        self.window.poll_serial()
        self.assertEqual(self.window.pulses[1].value(), 1300)
        self.window.flush_live()
        self.assertEqual(self.request(), {"id": 5, "cmd": "set", "ch2_us": 1300})
        self.window.pulses[1].setValue(1400)
        self.window.pulses[1].setValue(1450)
        self.window.flush_live()
        self.assertEqual(len(self.serial.writes), 5)
        self.serial.rx.extend(self.reply(ch2_us=1300, enable_mask=2))
        self.window.poll_serial()
        self.assertEqual(self.window.pulses[1].value(), 1450)
        self.window.flush_live()
        self.assertEqual(self.request(), {"id": 6, "cmd": "set", "ch2_us": 1450})

    def test_channel_disable_discards_queued_live_changes(self):
        self.serial.rx.extend(self.reply(enable_mask=5))
        self.window.poll_serial()
        self.window.enables[0].setChecked(False)
        self.window.channel_buttons[0].click()
        self.assertEqual(self.request(), {"id": 4, "cmd": "set", "enable_mask": 4})
        self.window.pulses[0].setValue(1250)
        self.serial.rx.extend(self.reply(enable_mask=4))
        self.window.poll_serial()
        self.window.flush_live()
        self.assertEqual(len(self.serial.writes), 4)

    def test_live_timer_sends_latest_value_for_one_enabled_channel(self):
        self.serial.rx.extend(self.reply(enable_mask=5))
        self.window.poll_serial()
        self.window.pulses[0].setValue(1200)
        self.window.pulses[0].setValue(1250)
        self.window.pulses[1].setValue(1300)
        QTest.qWait(debugger.LIVE_INTERVAL_MS + 80)
        self.assertEqual(len(self.serial.writes), 4)
        self.assertEqual(self.request(), {"id": 4, "cmd": "set", "ch1_us": 1250})

    def test_live_timeout_discards_queue(self):
        self.serial.rx.extend(self.reply())
        self.window.poll_serial()
        self.window.pulses[0].setValue(1200)
        self.window.flush_live()
        self.window.pulses[0].setValue(1300)
        self.window.deadline = 0
        self.window.poll_serial()
        self.window.flush_live()
        self.assertFalse(self.window.synced)
        self.assertFalse(self.window.live_pending)
        self.assertEqual(len(self.serial.writes), 4)

    def test_stale_reply_and_timeout_require_resync(self):
        self.serial.rx.extend(self.reply(id=999))
        self.window.poll_serial()
        self.assertEqual(self.window.pending_id, 3)
        self.window.deadline = 0
        self.window.poll_serial()
        self.assertIsNone(self.window.pending_id)
        self.assertFalse(self.window.apply_button.isEnabled())
        self.window.get_button.click()
        self.assertEqual(self.request()["cmd"], "info")
        self.respond(app="ONE-G-STC32G12K128", build="20261228-car2")
        self.ports(enable_mask=5)
        self.serial.rx.extend(self.reply())
        self.window.poll_serial()
        self.assertTrue(self.window.apply_button.isEnabled())

    def test_raw_json_assigns_id_and_surfaces_errors(self):
        self.serial.rx.extend(self.reply())
        self.window.poll_serial()
        self.window.raw.setText('{"id":999,"cmd":"set","ch1_us":1100}')
        self.window.raw_button.click()
        self.assertEqual(self.request(), {"id": 4, "cmd": "set", "ch1_us": 1100})
        self.serial.rx.extend(b'{"id":4,"ok":false,"error":"invalid_value"}\n')
        self.window.poll_serial()
        self.assertIn("invalid_value", self.window.status.text())
        self.window.raw.setText("not json")
        self.window.raw_button.click()
        self.assertEqual(len(self.serial.writes), 4)
        self.assertIn("JSON 格式错误", self.window.log.toPlainText())

    def test_raw_ports_and_rgb_replies(self):
        self.serial.rx.extend(self.reply())
        self.window.poll_serial()
        for request, response, expected in (
            (dict(cmd="ports_set", rgb_mask=1, input_mask=2),
             dict(rgb_mask=1, input_mask=2, enable_mask=4), "请重新读取"),
            (dict(cmd="ports_get"), dict(rgb_mask=1, input_mask=2, enable_mask=4, levels=0), "CH2 低"),
            (dict(cmd="rgb_get", channel=1),
             dict(channel=1, count=60, r=255, g=36, b=0, brightness=20), "60 颗"),
        ):
            self.window.raw.setText(json.dumps(request))
            self.window.raw_button.click()
            self.serial.rx.extend(json.dumps(dict(id=self.request()["id"], ok=True, **response)).encode() + b"\n")
            self.window.poll_serial()
            self.assertIn(expected, self.window.status.text())
            self.assertFalse(self.window.apply_button.isEnabled())

    def test_invalid_reply_and_oversized_frame(self):
        self.serial.rx.extend(self.reply(ch1_us=3000))
        self.window.poll_serial()
        self.assertFalse(self.window.apply_button.isEnabled())
        self.assertIn("回复无效", self.window.status.text())
        self.serial.rx.extend(b"x" * (debugger.MAX_RESPONSE + 1))
        self.window.poll_serial()
        self.assertTrue(self.serial.closed)
        self.assertIsNone(self.window.port)

    def test_write_failure_disconnects(self):
        self.serial.rx.extend(self.reply())
        self.window.poll_serial()
        with patch.object(self.serial, "write", side_effect=debugger.serial.SerialException("test")):
            self.window.get_button.click()
        self.assertTrue(self.serial.closed)
        self.assertIn("发送失败", self.window.status.text())

    def begin_modes(self, modes, enabled=0):
        self.pwm(enable_mask=enabled)
        for i, mode in enumerate(modes):
            self.window.mode_boxes[i].setCurrentIndex(mode)
        with patch.object(debugger.QMessageBox, "question", return_value=debugger.QMessageBox.Yes):
            self.window.mode_apply.click()
        self.assertEqual(self.request()["cmd"], "ports_get")
        self.ports(enable_mask=enabled)
        self.assertEqual(self.request()["cmd"], "get")
        self.pwm(enable_mask=enabled)
        self.assertEqual(self.request()["cmd"], "ports_set")

    def configure_mixed(self):
        self.begin_modes([1, 2, 0, 3], enabled=5)
        self.assertEqual(self.request(), dict(id=6, cmd="ports_set", rgb_mask=1, input_mask=2,
                                              spin_mask=8, ch4_us=1500))
        self.ports(1, 2, 8, 4)
        self.assertEqual(self.request()["cmd"], "ports_get")
        self.ports(1, 2, 8, 4, 2)
        self.assertEqual(self.request()["cmd"], "get")
        self.pwm(enable_mask=4, drive_mask=0, ch4_us=1500)
        self.assertIn("回读确认", self.window.status.text())
        self.assertTrue(self.window.synced)

    def test_mixed_mode_apply_excludes_non_positional_pwm(self):
        self.configure_mixed()
        self.assertEqual([b.isEnabled() for b in self.window.pulses], [False, False, True, False])
        self.window.apply_button.click()
        self.assertEqual(self.request(), dict(id=9, cmd="set", ch3_us=1502, enable_mask=4))

    def test_vibration_reserved(self):
        self.pwm(enable_mask=0)
        self.assertFalse(self.window.mode_boxes[0].model().item(4).isEnabled())
        self.window.scan_button.click()
        self.respond(app="ONE-G-STC32G12K128", build="20261229-vib1")
        self.respond(rgb_mask=0,input_mask=0,spin_mask=0,vib_mask=1,levels=0,enable_mask=0)
        self.pwm(enable_mask=0)
        self.assertEqual(self.window.mode_boxes[0].currentIndex(),4)
        self.assertFalse(self.window.pulses[0].isEnabled())
        self.window.vib_buttons[0].click()
        self.assertEqual(self.request()["cmd"],"vibrate")
        self.assertEqual(self.request()["channel"],1)
        self.respond(channel=1,ms=200)
        self.assertIn("200 ms",self.window.status.text())

    def test_light_readback_off_and_edit(self):
        self.configure_mixed()
        window = self.window
        window.tabs.setCurrentIndex(1)
        self.assertFalse(window.effects[0].isEnabled())  # car2, no effect field
        self.assertFalse(window.light_buttons[1]["on"].isEnabled())
        led = dict(channel=1, r=111, g=234, b=45, brightness=12, count=60)
        for key, box in window.lights[0].items():
            box.setValue(led[key])
        buttons = window.light_buttons[0]
        buttons["on"].click()
        self.assertEqual(self.request(), dict(id=9, cmd="rgb_set", **led))
        self.respond(**led)
        self.assertEqual(self.request(), dict(id=10, cmd="rgb_get", channel=1))
        self.respond(**led)
        self.assertIn("12%", window.light_labels[0].text())
        buttons["off"].click()
        self.assertEqual(self.request(), dict(id=11, cmd="rgb_set", channel=1, brightness=0))
        led["brightness"] = 0
        self.respond(**led)
        self.respond(**led)
        self.assertIn("亮度 0%", window.light_labels[0].text())
        self.assertEqual(window.lights[0]["brightness"].value(), 12)
        buttons["read"].click()
        self.respond(**led)
        self.assertEqual(window.lights[0]["brightness"].value(), 0)

    def test_effect_selection_and_readback(self):
        self.configure_mixed()
        window = self.window
        window.show_info(dict(app="ONE-G-STC32G12K128", build="20261228-car3", max_effect=2))
        window.update_controls()
        self.assertTrue(window.effects[0].isEnabled())
        self.assertFalse(window.effects[1].isEnabled())
        for effect, name in ((1, "流动彩虹"), (2, "呼吸灯"), (0, "单色常亮")):
            window.effects[0].setCurrentIndex(effect)
            self.assertEqual(window.swatches[0].isEnabled(), effect != 1)
            self.assertEqual(window.lights[0]["r"].isEnabled(), effect != 1)
            window.light_buttons[0]["on"].click()
            request = self.request()
            self.assertEqual(request["effect"], effect)
            values = {k: request[k] for k in (*debugger.LIGHT_KEYS, "channel", "effect")}
            self.respond(**values)
            self.assertEqual(self.request()["cmd"], "rgb_get")
            self.respond(**values)
            self.assertIn(name, window.status.text())
        window.light_buttons[0]["read"].click()
        self.respond(**{**values, "effect": 2})
        self.assertEqual(window.effects[0].currentIndex(), 2)
        window.light_buttons[0]["on"].click()
        self.respond(**{**values, "effect": 2})
        self.respond(**{**values, "effect": 0})
        self.assertIn("effect 写入未生效", window.status.text())
        self.assertFalse(window.effects[0].isEnabled())

    def test_custom_blink_and_breathe_readback(self):
        self.configure_mixed()
        w = self.window
        # A new probe selects the new preset even after a legacy connection.
        with patch.object(w, "pending_kind", "probe"):
            w.show_info(dict(app="ONE-G-STC32G12K128", build="20261229-rgb1", max_effect=3))
        w.update_controls()
        effect = w.effects[0]
        buttons = w.light_buttons[0]
        self.assertEqual(effect.currentIndex(), 1)
        self.assertEqual(w.lights[0]["brightness"].value(), 30)
        self.assertTrue(effect.model().item(3).isEnabled())
        effect.setCurrentIndex(3)
        on, off = w.timings[0][3]
        self.assertFalse(w.timings[0][2][0].isEnabled())
        self.assertEqual((on.value(), off.value()), (500, 500))
        on.setValue(200)
        off.setValue(299)
        old_request = self.request()
        buttons["on"].click()
        self.assertEqual(self.request(), old_request)
        self.assertIn("至少 500", w.status.text())
        for fx, first, second, label in ((3,200,800,"亮灯"), (2,650,1350,"渐亮"), (2,30000,30000,"渐亮")):
            effect.setCurrentIndex(fx)
            for box, ms in zip(w.timings[0][fx], (first, second)):
                self.assertTrue(box.isEnabled())
                box.setValue(ms)
            buttons["on"].click()
            data = self.request()
            self.assertEqual(data.pop("cmd"), "rgb_set")
            data.pop("id")
            self.assertEqual((data["effect"],data["on_ms"],data["off_ms"]),(fx,first,second))
            self.respond(**data)
            self.assertEqual(self.request()["cmd"], "rgb_get")
            self.respond(**data)
            self.assertIn(f"{label} {first} ms", w.light_labels[0].text())
            self.assertIn("Hz", w.light_labels[0].text())
        effect.setCurrentIndex(3)
        self.assertEqual((on.value(), off.value()), (200, 800))
        buttons["read"].click()
        data.update(effect=3, on_ms=111, off_ms=555)
        self.respond(**data)
        self.assertEqual((on.value(), off.value()), (111, 555))
        buttons["on"].click()
        self.respond(**data)
        self.respond(**{**data,"off_ms":556})
        self.assertIn("off_ms 写入未生效", w.status.text())
        self.assertFalse(buttons["on"].isEnabled())

    def test_offline_debugger_does_not_scan_ports(self):
        with patch.object(debugger.list_ports, "comports") as ports, patch.object(debugger.serial, "Serial") as serial:
            window = debugger.ServoDebugger(scan=False)
            try:
                self.assertEqual([box.currentIndex() for box in window.effects], [1]*4)
                self.assertEqual([row["brightness"].value() for row in window.lights], [30]*4)
                self.assertTrue(all(set(row) == {2,3} for row in window.timings))
                ports.assert_not_called()
                serial.assert_not_called()
            finally:
                window.close()

    def test_car1_ack_cannot_hide_mode_failure(self):
        self.begin_modes([1, 0, 0, 0])
        self.ports(0, 0)
        self.assertIn("rgb_mask 写入未生效", self.window.status.text())
        self.assertFalse(self.window.synced)
        self.assertFalse(self.window.light_buttons[0]["on"].isEnabled())
        self.assertEqual(len(self.serial.writes), 6)

    def test_correct_ack_but_lost_mode_is_detected(self):
        self.begin_modes([1, 0, 0, 0])
        self.ports(1, 0)
        self.ports(0, 0)
        self.assertIn("rgb_mask 写入未生效", self.window.status.text())
        self.assertFalse(self.window.synced)

    def test_correct_ack_but_lost_light_is_detected(self):
        self.configure_mixed()
        self.window.light_buttons[0]["on"].click()
        values = {key: self.request()[key] for key in (*debugger.LIGHT_KEYS, "channel")}
        self.respond(**values)
        self.respond(**{**values, "brightness": 0})
        self.assertIn("brightness 写入未生效", self.window.status.text())

    def test_inputs_and_no_overlap(self):
        self.configure_mixed()
        window = self.window
        self.assertIn("高 1", window.level_labels[1].text())
        self.assertEqual(window.level_labels[0].text(), "—")
        window.io_auto.click()
        self.assertTrue(window.io_timer.isActive())
        window.poll_inputs()
        self.assertEqual(len(self.serial.writes), 9)
        self.assertEqual(self.request()["cmd"], "ports_get")
        before = window.pending_id, window.pending_kind
        window.handle_reply(b'{"event":"io","input_mask":2,"levels":0,"changed":2}')
        self.assertIn("主动上报", window.sample_label.text())
        self.assertIn("低 0", window.level_labels[1].text())
        window.handle_reply(b'{"event":"io","input_mask":2,"levels":7,"changed":2}')
        self.assertIn("低 0", window.level_labels[1].text())
        self.assertEqual(before, (window.pending_id, window.pending_kind))
        self.ports(1, 2, 8, 4, 0)
        self.assertIn("低 0", window.level_labels[1].text())
        window.tabs.setCurrentIndex(1)
        self.assertFalse(window.io_timer.isActive())
        window.tabs.setCurrentIndex(0)
        window.io_auto.click()
        self.ports(1, 2, 8, 4, 1)  # a non-input bit in levels
        self.assertFalse(window.io_timer.isActive())
        self.assertFalse(window.io_read.isEnabled())

    def test_no_overwrite_on_concurrent_port_change(self):
        self.pwm(enable_mask=0)
        self.window.mode_boxes[0].setCurrentIndex(1)
        with patch.object(debugger.QMessageBox, "question", return_value=debugger.QMessageBox.No):
            self.window.mode_apply.click()
        self.assertEqual(len(self.serial.writes), 3)
        with patch.object(debugger.QMessageBox, "question", return_value=debugger.QMessageBox.Yes):
            self.window.mode_apply.click()
        self.ports(input_mask=8)
        self.assertIn("本次未写入", self.window.status.text())
        self.assertFalse(any(json.loads(b)["cmd"] == "ports_set" for b in self.serial.writes))

    def test_legacy_probe_never_writes(self):
        self.pwm()
        self.window.scan_button.click()
        self.respond(ok=False, error="unknown_command")
        self.respond(ok=False, error="unknown_command")
        self.pwm()
        self.assertIn("旧版", self.window.firmware.text())
        self.assertTrue(self.window.apply_button.isEnabled())
        self.assertFalse(self.window.mode_apply.isEnabled())
        self.assertFalse(self.window.io_read.isEnabled())
        self.assertFalse(self.window.light_buttons[0]["on"].isEnabled())
        self.assertEqual([json.loads(b)["cmd"] for b in self.serial.writes], ["info", "ports_get", "get"]*2)

    def test_timeout_stops_input_monitor(self):
        self.configure_mixed()
        self.window.io_auto.click()
        self.window.deadline = 0
        self.window.poll_serial()
        self.assertFalse(self.window.io_timer.isActive())
        self.assertIn("超时", self.window.status.text())


@unittest.skipUnless(hasattr(os, "openpty"), "需要 Unix 伪终端")
class SerialIntegrationTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.app = QApplication.instance() or QApplication([])

    def test_real_serial_transport_over_pty(self):
        master, slave = os.openpty()
        window = debugger.ServoDebugger()
        try:
            window.ports.setEditText(os.ttyname(slave))
            window.toggle_connection()
            for number, cmd, state in (
                (1, "info", dict(app="ONE-G-STC32G12K128", build="20261228-car2")),
                (2, "ports_get", dict(rgb_mask=0, input_mask=0, spin_mask=0, enable_mask=0, levels=0))
            ):
                self.assertEqual(json.loads(os.read(master, 256)), {"cmd": cmd, "id": number})
                os.write(master, json.dumps(dict(id=number, ok=True, **state)).encode()+b"\n")
                for _ in range(50):
                    window.poll_serial()
                    if window.pending_id != number:
                        break
                    QTest.qWait(5)
                self.assertEqual(window.pending_id, number + 1)
            self.assertEqual(json.loads(os.read(master, 256)), {"cmd": "get", "id": 3})
            os.write(master, b'{"id":3,"ok":true,"ch1_us":1500,"ch2_us":1500,'
                     b'"ch3_us":1500,"ch4_us":1500,"enable_mask":0}\n')
            # A PTY write can complete before the slave reports in_waiting.
            for _ in range(50):
                window.poll_serial()
                if window.pending_id is None:
                    break
                QTest.qWait(5)
            self.assertTrue(window.apply_button.isEnabled())
            window.pulses[0].setValue(1200)
            window.enables[0].setChecked(True)
            window.apply_button.click()
            self.assertEqual(json.loads(os.read(master, 256)),
                             {"id": 4, "cmd": "set", "ch1_us": 1200, "ch2_us": 1500,
                              "ch3_us": 1500, "ch4_us": 1500, "enable_mask": 1})
        finally:
            window.close()
            os.close(slave)
            os.close(master)


if __name__ == "__main__":
    unittest.main()
