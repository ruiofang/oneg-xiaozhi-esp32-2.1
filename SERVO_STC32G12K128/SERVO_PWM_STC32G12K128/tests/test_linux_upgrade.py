"""Offline tests for the standalone Linux updater. No access to USB devices."""
import contextlib
import io
import json
from pathlib import Path
import sys
import tempfile
import threading
from types import SimpleNamespace
import unittest
from unittest.mock import Mock, patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import stc
import stc_upgrade as upgrade
from test_stc_tool import FakeHid


@unittest.skipUnless(sys.platform.startswith("linux"), "Linux USB layout")
class LinuxUpgradeTest(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.usb = Path(tmp.name) / "usb"
        self.tty = Path(tmp.name) / "tty"
        self.board = self.usb / "3-9"
        self.interface = self.board / "3-9:1.0"
        self.interface.mkdir(parents=True)
        (self.board / "idVendor").write_text("34bf\n")
        (self.board / "idProduct").write_text("ff02\n")
        (self.tty / "ttyACM0").mkdir(parents=True)
        (self.tty / "ttyACM0/device").symlink_to(self.interface)
        self.port = "/dev/ttyACM0"
        self.target = upgrade.Target(self.port, self.board, False)
        patches = contextlib.ExitStack()
        self.addCleanup(patches.close)
        patches.enter_context(patch.object(stc, "TTY_SYSFS", self.tty))
        patches.enter_context(patch.object(stc, "USB_SYSFS", self.usb))
        self.hid = Mock()
        self.hid.enumerate.return_value = []
        patches.enter_context(patch.dict(sys.modules, {"hid": self.hid}))
        self.switch = patches.enter_context(patch.object(stc, "cdc_isp"))
        self.output = patches.enter_context(contextlib.redirect_stdout(io.StringIO()))

    @unittest.skipUnless(stc.DEFAULT_HEX.is_file(), "requires the native HEX")
    def test_complete_cdc_transfer_uses_same_usb_location_after_renumbering(self):
        code = stc.load_image(stc.DEFAULT_HEX)
        expected = stc.identify_code(code)
        self.assertTrue(expected)
        fake = FakeHid()

        def write(frame):
            size = fake.write(frame)
            if fake.messages[-1] == b"\xff":
                (self.tty / "ttyACM0").rename(self.tty / "ttyACM2")
            return size

        handle = Mock(write=write, read=fake.read)
        self.hid.device.return_value = handle
        self.hid.enumerate.side_effect = lambda *_: (
            [{"path": b"3-6:1.0"}, {"path": b"3-9:1.0"}] if self.switch.called else [])
        progress = []
        with patch("stc_upgrade.query_application", return_value=expected) as query, patch("time.sleep"):
            result = upgrade.run_operation(self.target, code, threading.Event(),
                                           lambda n, _: progress.append(n))
        self.switch.assert_called_once_with(self.port)
        handle.open_path.assert_called_once_with(b"3-9:1.0")
        handle.close.assert_called_once()
        query.assert_called_once_with("/dev/ttyACM2")
        self.assertEqual(result[0], "升级成功")
        self.assertEqual(progress, sorted(progress))
        blocks = [m for m in fake.messages if m[0] in (0x22, 0x02)]
        self.assertEqual([int.from_bytes(m[1:3], "big") for m in blocks], list(range(0, len(code), 64)))
        self.assertEqual(b"".join(m[5:] for m in blocks)[:len(code)], code)
        self.assertEqual(fake.messages[-1], b"\xff")

    def test_unsupported_info_is_not_a_timeout_or_a_firmware_version(self):
        with patch("serial.Serial") as serial, patch("time.monotonic_ns", return_value=71):
            device = serial.return_value.__enter__.return_value
            device.read_until.return_value = b'{"id":71,"ok":false,"error":"unknown_command"}\n'
            title, detail = upgrade.run_operation(self.target, None, threading.Event(), Mock())
            self.assertIn("不支持", title)
            self.assertIn("unknown_command", detail)
            self.assertIn("CDC", detail)
            with patch.object(sys, "argv", ["ONE-G-STC-Upgrade", "status"]):
                with self.assertRaisesRegex(SystemExit, "unknown_command"):
                    upgrade.main()
            with patch("time.sleep"):
                self.assertFalse(stc.check_restart(self.board, "expected")[0])
            for packet in (b"", b'{"id":72,"ok":false,"error":"unknown_command"}\n'):
                device.read_until.return_value = packet
                self.assertEqual(stc.query_application(self.port), "")
            for call in device.write.call_args_list:
                self.assertEqual(json.loads(call.args[0]), {"id": 71, "cmd": "info"})
        self.hid.device.assert_not_called()
        self.switch.assert_not_called()

    def test_list_only_enumerates(self):
        self.hid.enumerate.return_value = [{"path": b"3-6:1.0"}]
        with patch.object(sys, "argv", ["ONE-G-STC-Upgrade", "--list"]), patch("serial.Serial") as serial:
            upgrade.main()
        self.assertIn("/dev/ttyACM0  ·  USB 3-9", self.output.getvalue())
        self.assertIn("USB Writer  ·  USB 3-6", self.output.getvalue())
        serial.assert_not_called()
        self.hid.device.assert_not_called()
        self.switch.assert_not_called()

    def test_missing_or_wrong_hid_package_stops_before_mode_switch(self):
        for bad in (None, SimpleNamespace(enumerate=lambda *_: [])):
            with patch.dict(sys.modules, {"hid": bad}):
                with self.assertRaisesRegex(ValueError, "hidapi"):
                    stc.UsbIsp(port=self.port)
        self.switch.assert_not_called()

    def test_bundled_cli_uses_embedded_hex_and_checks_serial_before_write(self):
        image = self.usb / "内置 版本.hex"
        image.touch()
        code = b'"app":"ONE-G-STC32G12K128","build":"test"'
        with patch.object(upgrade, "BUNDLED", image), patch("stc.load_image", return_value=code) as load, \
                patch.object(sys, "argv", ["ONE-G-STC-Upgrade", "flash-cdc", "--port", self.port]), \
                patch.dict(sys.modules, {"serial": None}):
            with self.assertRaisesRegex(SystemExit, "pyserial"):
                upgrade.main()
            load.assert_called_once_with(image)
        self.switch.assert_not_called()
        self.hid.device.assert_not_called()

    @unittest.skipUnless(stc.DEFAULT_HEX.is_file(), "requires the native HEX")
    def test_check_never_opens_devices(self):
        with patch("serial.Serial") as serial, patch.object(sys, "argv", ["ONE-G-STC-Upgrade", "--check"]):
            upgrade.main()
        self.hid.enumerate.assert_not_called()
        self.hid.device.return_value.open_path.assert_not_called()
        serial.assert_not_called()
        self.assertIn("HID OK", self.output.getvalue())
        self.assertIn(stc.identify_code(stc.load_image(stc.DEFAULT_HEX)), self.output.getvalue())


if __name__ == "__main__":
    unittest.main()
