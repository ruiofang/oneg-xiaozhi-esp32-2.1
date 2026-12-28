"""No hardware required. Windows packet, port selection, write and restart checks."""
import contextlib
import io
from pathlib import Path
from types import SimpleNamespace
import sys
import tempfile
import threading
import unittest
from unittest.mock import Mock, patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import build_windows
import stc
import stc_upgrade as upgrade
import windows_usb
from test_stc_tool import FakeHid


class WindowsUpgradeTest(unittest.TestCase):
    def test_runtime_archive_fallback_and_current_priority(self):
        with tempfile.TemporaryDirectory() as folder:
            tools = Path(folder)
            current = tools / "ONE-G-USB-Batch-windows-x64.zip"
            backup = tools / "历史备份" / current.name
            self.assertEqual(build_windows.default_runtime(tools), current)
            backup.parent.mkdir()
            backup.touch()
            self.assertEqual(build_windows.default_runtime(tools), backup)
            current.touch()
            self.assertEqual(build_windows.default_runtime(tools), current)

    @unittest.skipUnless(stc.DEFAULT_HEX.is_file(), "build-native.sh must generate the production HEX first")
    def test_complete_windows_transfer_of_bundled_hex(self):
        code = stc.load_image(stc.DEFAULT_HEX)
        expected = upgrade.identify_code(code)
        self.assertTrue(expected)
        # Reassemble exactly the report stream the Windows HID backend receives.
        for size in (64, 128):
            fake = FakeHid()
            partial = bytearray()

            def write(report):
                self.assertEqual(len(report), size + 1)
                self.assertEqual(report[0], 0)
                partial.extend(report[1:])
                if len(partial) >= 2 + int.from_bytes(partial[3:5], "big"):
                    fake.write(b"\0" + partial)
                    partial.clear()
                return len(report)

            target = upgrade.Target("writer", "USB(3)", True)
            handle = Mock(write=write, read=fake.read)
            hid = SimpleNamespace(enumerate=lambda *_: [{"path": b"writer"}], device=lambda: handle)
            progress = []
            with patch.dict(sys.modules, {"hid": hid}), patch("stc.os.name", "nt"), \
                    patch("windows_usb.writer_report_size", return_value=size), \
                    patch("stc_upgrade.targets", return_value=[target]), \
                    patch("windows_usb.cdc_ports", return_value={"COM12": "USB(3)"}), \
                    patch("stc_upgrade.query_application", return_value=expected), \
                    patch("time.sleep"), contextlib.redirect_stdout(io.StringIO()):
                result = upgrade.run_operation(target, code, threading.Event(), lambda n, _: progress.append(n))
            self.assertEqual(result[0], "升级成功")
            self.assertEqual(progress, sorted(progress))
            self.assertFalse(partial)
            blocks = [m for m in fake.messages if m[0] in (0x22, 0x02)]
            self.assertEqual([int.from_bytes(m[1:3], "big") for m in blocks], list(range(0, len(code), 64)))
            self.assertEqual(b"".join(m[5:] for m in blocks)[:len(code)], code)
            self.assertEqual(fake.messages[-1], b"\xff")

    def test_windows_hid_report_boundaries(self):
        for msg in (b"\0\0", b"\x22\0\0\x5a\xa5"+bytes(range(64)), b"\xff"):
            frame = stc.make_packet(msg)
            for size in (64, 128):
                device = Mock()
                device.write.side_effect = len
                windows_usb.write_reports(device, frame, size)
                packets = [call.args[0] for call in device.write.call_args_list]
                self.assertTrue(all(p[0] == 0 and len(p) == size+1 for p in packets))
                self.assertEqual(b"".join(p[1:] for p in packets)[:len(frame)-1], frame[1:])
        with self.assertRaisesRegex(ValueError, "不完整"):
            windows_usb.write_reports(Mock(write=lambda data: 0), frame, 64)

    def test_never_substitute_another_writer(self):
        cdc = upgrade.Target("COM11", "PCIROOT(2)#USB(1)", False)
        other = upgrade.Target("writer2", "PCIROOT(2)#USB(2)", True)
        self.assertEqual(upgrade.select_target(None, [cdc]), cdc)
        with self.assertRaisesRegex(ValueError, "多个"):
            upgrade.select_target(None, [other, cdc])
        with self.assertRaisesRegex(ValueError, "变化"):
            upgrade.select_target(cdc, [other])
        writers = [{"path": b"other"}, {"path": b"target"}]
        with patch("windows_usb.cdc_ports", return_value={"COM11": cdc.location}), \
                patch("windows_usb.usb_location", side_effect=[other.location, cdc.location]), \
                patch("stc.cdc_isp") as switch:
            devices = windows_usb.wait_for_writer("COM11", Mock(enumerate=lambda *_: writers), 2)
            switch.assert_called_once_with("COM11")
            self.assertEqual(devices, [writers[1]])

    def test_missing_port_and_cancellation_do_not_trigger_bootloader(self):
        with patch("windows_usb.cdc_ports", return_value={"COM22": ""}), patch("stc.cdc_isp") as switch:
            with self.assertRaises(ValueError):
                windows_usb.wait_for_writer("COM22", None, 0)
            switch.assert_not_called()
        cancelled = threading.Event()
        cancelled.set()
        with patch("stc_upgrade.targets", return_value=[]), patch("stc.UsbIsp") as writer:
            self.assertEqual(upgrade.run_operation(None, b"test", cancelled, Mock())[0], "已取消")
            writer.assert_not_called()

    def test_write_requires_identity_after_reset(self):
        target = upgrade.Target("path", "port", True)
        code = (b'\x02\x00\xff..."app":"ONE-G-STC32G12K128","build":"test_v1"'+b"\xff"*260)
        for build, expected in [("test_v1","升级成功"), ("old","写入完成，应用未确认")]:
            handle = FakeHid()
            handle.open_path = lambda path: None
            handle.close = lambda: None
            hid = SimpleNamespace(enumerate=lambda *_: [{"path": b"path"}], device=lambda: handle)
            with patch.dict(sys.modules, {"hid": hid}), patch("stc_upgrade.targets", return_value=[target]), \
                    patch("windows_usb.cdc_ports", return_value={"COM7": "other", "COM8": "port"}), \
                    patch("stc_upgrade.query_application", return_value=build) as identify, \
                    patch("time.sleep"):
                result = upgrade.run_operation(target, code, threading.Event(), Mock())
                identify.assert_called_once_with("COM8")
                self.assertEqual(result[0], expected)
                self.assertEqual(handle.messages[-1], b"\xff")
                flashed = b"".join(m[5:] for m in handle.messages if m[0] in (0x22, 0x02))
                self.assertEqual(flashed[:len(code)], code)
        self.assertFalse(upgrade.check_restart("", "test_v1")[0])
        self.assertFalse(upgrade.check_restart("port", "test_v1", timeout=0)[0])


if __name__ == "__main__":
    unittest.main()
