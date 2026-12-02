import importlib.util
import json
import os
from pathlib import Path
import unittest
from unittest.mock import patch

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
        factory.assert_called_once_with("/dev/test", 115200, timeout=0, write_timeout=1)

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
        self.assertEqual(self.request(), {"cmd": "get", "id": 1})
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
        self.assertEqual(len(self.serial.writes), 1)
        self.window.apply_button.click()
        self.assertEqual(self.request(), {"cmd": "set", "id": 2, "ch1_us": 1200,
                                         "ch2_us": 1501, "ch3_us": 1502,
                                         "ch4_us": 1503, "enable_mask": 7})
        self.assertFalse(self.window.apply_button.isEnabled())
        self.serial.rx.extend(self.reply(ch1_us=1200, enable_mask=7))
        self.window.poll_serial()
        self.window.disable_button.click()
        self.assertEqual(self.request(), {"cmd": "set", "id": 3, "enable_mask": 0})

    def test_single_channel_enable_and_live_coalescing(self):
        self.serial.rx.extend(self.reply(enable_mask=0))
        self.window.poll_serial()
        self.window.pulses[1].setValue(1200)
        self.window.flush_live()
        self.assertEqual(len(self.serial.writes), 1)
        self.window.enables[1].setChecked(True)
        self.window.channel_buttons[1].click()
        self.assertEqual(self.request(), {"id": 2, "cmd": "set", "ch2_us": 1200, "enable_mask": 2})
        self.window.pulses[1].setValue(1300)
        self.serial.rx.extend(self.reply(ch2_us=1200, enable_mask=2))
        self.window.poll_serial()
        self.assertEqual(self.window.pulses[1].value(), 1300)
        self.window.flush_live()
        self.assertEqual(self.request(), {"id": 3, "cmd": "set", "ch2_us": 1300})
        self.window.pulses[1].setValue(1400)
        self.window.pulses[1].setValue(1450)
        self.window.flush_live()
        self.assertEqual(len(self.serial.writes), 3)
        self.serial.rx.extend(self.reply(ch2_us=1300, enable_mask=2))
        self.window.poll_serial()
        self.assertEqual(self.window.pulses[1].value(), 1450)
        self.window.flush_live()
        self.assertEqual(self.request(), {"id": 4, "cmd": "set", "ch2_us": 1450})

    def test_channel_disable_discards_queued_live_changes(self):
        self.serial.rx.extend(self.reply(enable_mask=5))
        self.window.poll_serial()
        self.window.enables[0].setChecked(False)
        self.window.channel_buttons[0].click()
        self.assertEqual(self.request(), {"id": 2, "cmd": "set", "enable_mask": 4})
        self.window.pulses[0].setValue(1250)
        self.serial.rx.extend(self.reply(enable_mask=4))
        self.window.poll_serial()
        self.window.flush_live()
        self.assertEqual(len(self.serial.writes), 2)

    def test_live_timer_sends_latest_value_for_one_enabled_channel(self):
        self.serial.rx.extend(self.reply(enable_mask=5))
        self.window.poll_serial()
        self.window.pulses[0].setValue(1200)
        self.window.pulses[0].setValue(1250)
        self.window.pulses[1].setValue(1300)
        QTest.qWait(debugger.LIVE_INTERVAL_MS + 80)
        self.assertEqual(len(self.serial.writes), 2)
        self.assertEqual(self.request(), {"id": 2, "cmd": "set", "ch1_us": 1250})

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
        self.assertEqual(len(self.serial.writes), 2)

    def test_stale_reply_and_timeout_require_resync(self):
        self.serial.rx.extend(self.reply(id=999))
        self.window.poll_serial()
        self.assertEqual(self.window.pending_id, 1)
        self.window.deadline = 0
        self.window.poll_serial()
        self.assertIsNone(self.window.pending_id)
        self.assertFalse(self.window.apply_button.isEnabled())
        self.window.get_button.click()
        self.serial.rx.extend(self.reply())
        self.window.poll_serial()
        self.assertTrue(self.window.apply_button.isEnabled())

    def test_raw_json_assigns_id_and_surfaces_errors(self):
        self.serial.rx.extend(self.reply())
        self.window.poll_serial()
        self.window.raw.setText('{"id":999,"cmd":"set","ch1_us":1100}')
        self.window.raw_button.click()
        self.assertEqual(self.request(), {"id": 2, "cmd": "set", "ch1_us": 1100})
        self.serial.rx.extend(b'{"id":2,"ok":false,"error":"invalid_value"}\n')
        self.window.poll_serial()
        self.assertIn("invalid_value", self.window.status.text())
        self.window.raw.setText("not json")
        self.window.raw_button.click()
        self.assertEqual(len(self.serial.writes), 2)
        self.assertIn("JSON 格式错误", self.window.log.toPlainText())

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
            self.assertEqual(json.loads(os.read(master, 256)), {"cmd": "get", "id": 1})
            os.write(master, b'{"id":1,"ok":true,"ch1_us":1500,"ch2_us":1500,'
                     b'"ch3_us":1500,"ch4_us":1500,"enable_mask":0}\n')
            window.poll_serial()
            self.assertTrue(window.apply_button.isEnabled())
            window.pulses[0].setValue(1200)
            window.enables[0].setChecked(True)
            window.apply_button.click()
            self.assertEqual(json.loads(os.read(master, 256)),
                             {"id": 2, "cmd": "set", "ch1_us": 1200, "ch2_us": 1500,
                              "ch3_us": 1500, "ch4_us": 1500, "enable_mask": 1})
        finally:
            window.close()
            os.close(slave)
            os.close(master)


if __name__ == "__main__":
    unittest.main()
