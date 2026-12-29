import contextlib
import io
import json
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import Mock, patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import stc
from stc import UsbIsp, cdc_writer_devices, load_image, main, read_packet, usb_writer_node, wait_for_usb_writers


def hex_record(kind, address, data=b""):
    body = bytes([len(data)]) + address.to_bytes(2, "big") + bytes([kind]) + data
    return ":" + (body + bytes([-sum(body) & 255])).hex() + "\n"


def hid_reply(data):
    body = b"\x68" + (len(data) + 6).to_bytes(2, "big") + data
    return (b"\x46\xb9" + body + sum(body).to_bytes(2, "big") + b"\x16").ljust(64, b"\0")


class FakeHid:
    def __init__(self, chip=0xF7E3, clock=24000000, fail_write=False, trim=0x46):
        self.messages = []
        self.chip = chip
        self.clock = clock
        self.fail_write = fail_write
        self.trim = trim

    def write(self, frame):
        assert frame[:4] == b"\0\x46\xb9\x6a"
        size = int.from_bytes(frame[4:6], "big")
        body = frame[3:size]
        assert int.from_bytes(frame[size:size + 2], "big") == sum(body) & 0xFFFF
        assert frame[size + 2] == 0x16
        assert (len(frame) - 1) % 64 == 0
        self.messages.append(bytes(frame[6:size]))
        return len(frame)

    def read(self, _size, _timeout):
        cmd = self.messages[-1][0]
        if cmd == 0:
            info = bytearray(27)
            info[1:5] = self.clock.to_bytes(4, "big")
            info[9] = 0xFF
            info[12:17] = b"\x3e\xbf\xed\xf5\x00"
            info[17:19] = b"\x74U"
            info[20:22] = self.chip.to_bytes(2, "big")
            info[22] = 0x12
            info[26] = self.trim
            return hid_reply(info)
        if cmd in (0x22, 0x02):
            return hid_reply(b"\x02\x46" if self.fail_write else b"\x02\x54")
        if cmd == 0x07:
            return hid_reply(b"\x07\x54")
        if cmd == 0x04:
            return hid_reply(b"\x04\x54")
        return hid_reply(bytes([cmd]))


class StcToolTest(unittest.TestCase):
    def test_status_discovery_skips_esp32_and_never_enters_isp(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            for n, ids in enumerate((stc.CDC_USB_ID, (0x303a, 0x1001))):
                usb = root / f"usb-{n}"
                tty = root / f"ttyACM{n}"
                tty.mkdir()
                (usb / "interface").mkdir(parents=True)
                (tty / "device").symlink_to(usb / "interface")
                for key, number in zip(("idVendor", "idProduct"), ids):
                    (usb / key).write_text(f"{number:04x}")
            with patch("stc.TTY_SYSFS", root), patch("stc.cdc_isp") as boot, \
                    patch("stc.query_application", return_value="20261228-car2") as query, \
                    patch.object(sys, "argv", ["stc.py", "status"]), contextlib.redirect_stdout(io.StringIO()):
                main()
                query.assert_called_once_with("/dev/ttyACM0")
                boot.assert_not_called()

    def test_query_requires_correct_id_and_application(self):
        with patch("serial.Serial") as serial, patch("stc.time.monotonic_ns", return_value=1):
            device = serial.return_value.__enter__.return_value
            payload = dict(id=1, ok=True, app=stc.APP, build="20261228-car2")
            for change in (dict(id=2), dict(id=True), dict(app="other"), dict(ok=False), dict(build="")):
                device.read_until.return_value = json.dumps({**payload, **change}).encode() + b"\n"
                self.assertEqual(stc.query_application("/dev/ttyACM0"), "")
            device.read_until.return_value = json.dumps(payload).encode() + b"\n"
            self.assertEqual(stc.query_application("/dev/ttyACM0"), payload["build"])
            device.read_until.side_effect = [b'{"event":"io","input_mask":1,"levels":1,"changed":1}\n',
                                             json.dumps(payload).encode() + b"\n"]
            self.assertEqual(stc.query_application("/dev/ttyACM0"), payload["build"])
            for call in device.write.call_args_list:
                self.assertEqual(json.loads(call.args[0]), {"id": 1, "cmd": "info"})

    def test_cli_requires_running_build_on_same_usb_port(self):
        code = b'"app":"ONE-G-STC32G12K128","build":"new"'
        location = Path("/sys/usb/3-9")
        for actual in ("old", "new"):
            with patch.object(sys, "argv", ["stc.py", "flash-cdc"]), \
                    patch("stc.load_image", return_value=code), patch("stc.UsbIsp") as isp, \
                    patch("stc.hid_usb_device", return_value=location), patch("stc.time.sleep"), \
                    patch("stc.cdc_ports", return_value={"/dev/ttyACM0": Path("/other"), "/dev/ttyACM3": location}), \
                    patch("stc.query_application", return_value=actual) as query, contextlib.redirect_stdout(io.StringIO()):
                if actual == "old":
                    with self.assertRaisesRegex(SystemExit, "不符"):
                        main()
                else:
                    main()
                isp.return_value.__enter__.return_value.flash.assert_called_once_with(code)
                query.assert_called_once_with("/dev/ttyACM3")

    def test_hex_checksum_bank_and_gaps(self):
        start = b"\x02\x00\xcf"
        image = (hex_record(4, 0, b"\x00\xff") + hex_record(0, 0, start)
                 + hex_record(0, 4, b"\x11") + hex_record(1, 0))
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "test.hex"
            path.write_text(image, encoding="ascii")
            self.assertEqual(load_image(path), start + b"\xff\x11")
            path.write_text(image[:-3] + "00\n", encoding="ascii")
            with self.assertRaises(ValueError):
                load_image(path)
            path.write_text(hex_record(4, 0, b"\x00\xfe") +
                            hex_record(0, 0, start) + hex_record(1, 0), encoding="ascii")
            with self.assertRaises(ValueError):
                load_image(path)

    def test_corrupt_reply(self):
        frame = bytearray(hid_reply(b"\x12"))
        self.assertEqual(read_packet(frame), b"\x12")
        frame[5] ^= 1
        with self.assertRaises(ValueError):
            read_packet(frame)

    def test_resolves_libusb_and_hidraw_paths(self):
        with tempfile.TemporaryDirectory() as tmp, patch("stc.USB_SYSFS", Path(tmp)):
            device = Path(tmp) / "3-9.2"
            device.mkdir()
            for key, value in {"idVendor": "34bf", "idProduct": "1001", "busnum": "3", "devnum": "19"}.items():
                (device / key).write_text(value + "\n", encoding="ascii")
            self.assertEqual(usb_writer_node("3-9.2:1.0"), Path("/dev/bus/usb/003/019"))
            (device / "idProduct").write_text("1234\n", encoding="ascii")
            self.assertIsNone(usb_writer_node("3-9.2:1.0"))
        self.assertEqual(usb_writer_node("/dev/hidraw2"), Path("/dev/hidraw2"))
        self.assertIsNone(usb_writer_node("/dev/hidraw2/../other"))

    def test_missing_permissions_requests_authorization_then_retries_once(self):
        hid = Mock()
        hid.enumerate.return_value = [{"path": b"3-9:1.0"}]
        hid.device.return_value.open_path.side_effect = [OSError("open failed"), None]
        node = Mock()
        node.exists.return_value = True
        with patch.dict(sys.modules, {"hid": hid}), patch("stc.usb_writer_node", return_value=node), \
                patch("stc.os.access", return_value=False), patch("stc.install_usb_writer_access") as install:
            with UsbIsp() as isp:
                self.assertIs(isp.handle, hid.device.return_value)
        install.assert_called_once()
        self.assertEqual(hid.device.return_value.open_path.call_count, 2)
        hid.device.return_value.close.assert_called_once()

    def test_open_failure_with_access_does_not_request_authorization(self):
        hid = Mock()
        hid.enumerate.return_value = [{"path": b"/dev/hidraw2"}]
        hid.device.return_value.open_path.side_effect = OSError("busy")
        node = Mock()
        node.exists.return_value = True
        with patch.dict(sys.modules, {"hid": hid}), patch("stc.usb_writer_node", return_value=node), \
                patch("stc.os.access", return_value=True), patch("stc.install_usb_writer_access") as install:
            with self.assertRaisesRegex(ValueError, "占用"):
                UsbIsp()
        install.assert_not_called()
        hid.device.return_value.open_path.assert_called_once()

    def test_cdc_waits_for_the_matching_writer_on_the_same_usb_port(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            usb = root / "usb"
            tty = root / "tty" / "ttyACM0"
            tty.mkdir(parents=True)
            target = usb / "3-9.2"
            interface = target / "3-9.2:1.0"
            interface.mkdir(parents=True)
            (target / "idVendor").write_text("34bf\n", encoding="ascii")
            (target / "idProduct").write_text("ff02\n", encoding="ascii")
            (tty / "device").symlink_to(interface)
            hidraw = root / "hidraw" / "hidraw7"
            hidraw.mkdir(parents=True)
            (hidraw / "device").symlink_to(interface)
            other = {"path": b"3-8:1.0"}
            hid = Mock()
            for path in (b"3-9.2:1.0", b"/dev/hidraw7"):
                writer = {"path": path}
                hid.enumerate.side_effect = [[other], [other, writer]]
                with patch("stc.USB_SYSFS", usb), patch("stc.TTY_SYSFS", tty.parent), \
                        patch("stc.HIDRAW_SYSFS", hidraw.parent), patch("stc.cdc_isp") as boot, \
                        patch("stc.time.sleep"):
                    self.assertEqual(cdc_writer_devices("/dev/ttyACM0", hid), [writer])
                    boot.assert_called_once_with("/dev/ttyACM0")

    def test_cdc_does_not_switch_unmatched_serial_devices(self):
        with patch("stc.usb_parent", return_value=None), patch("stc.cdc_isp") as boot:
            with self.assertRaisesRegex(ValueError, "不是 STC CDC"):
                cdc_writer_devices("/dev/ttyACM0", Mock())
        boot.assert_not_called()

    def test_cdc_timeout_does_not_use_another_writer(self):
        hid = Mock()
        hid.enumerate.return_value = [{"path": b"3-8:1.0"}]
        with patch("stc.usb_parent", return_value=Path("/sys/bus/usb/devices/3-9")), \
                patch("stc.read_usb_id", return_value=(0x34BF, 0xFF02)), patch("stc.cdc_isp"):
            with self.assertRaisesRegex(ValueError, "同一 USB 端口未出现"):
                cdc_writer_devices("/dev/ttyACM0", hid, timeout=0)

    def test_wait_for_explicit_writer_ignores_other_devices(self):
        hid = Mock()
        other = {"path": b"3-8:1.0"}
        writer = {"path": b"3-9:1.0"}
        hid.enumerate.side_effect = [[other], [other, writer]]
        output = io.StringIO()
        with patch("stc.time.sleep"), contextlib.redirect_stdout(output):
            self.assertEqual(wait_for_usb_writers(hid, "3-9:1.0", 60), [other, writer])
        self.assertIn("SW1", output.getvalue())

    def test_wait_timeout_does_not_select_other_writer(self):
        hid = Mock()
        hid.enumerate.return_value = [{"path": b"3-8:1.0"}]
        with patch("stc.time.monotonic", side_effect=[100, 100.5, 101]), \
                patch("stc.time.sleep"), contextlib.redirect_stdout(io.StringIO()):
            with self.assertRaisesRegex(ValueError, "等待 USB Writer 3-9:1.0 超时"):
                wait_for_usb_writers(hid, "3-9:1.0", 1)

    def test_loop_waits_for_a_new_connection_and_continues_after_a_write_failure(self):
        path = "3-9:1.0"
        writer = [{"path": path.encode()}]
        boards = [FakeHid(clock=0xffffffff), FakeHid(fail_write=True), FakeHid()]
        for board in boards:
            board.open_path = Mock()
            board.close = Mock()
        hid = Mock()
        hid.enumerate.side_effect = [writer, writer, writer, writer, [], writer, writer, KeyboardInterrupt]
        hid.device.side_effect = boards
        output, errors = io.StringIO(), io.StringIO()
        with patch.dict(sys.modules, {"hid": hid}), \
                patch.object(sys, "argv", ["stc.py", "flash", "--loop", "--path", path, "batch.hex"]), \
                patch("stc.usb_writer_address", side_effect=[5, 5, 6, 6, 6, 7, 7]), \
                patch("stc.load_image", return_value=bytes(range(129))) as load, \
                patch("stc.time.sleep"), contextlib.redirect_stdout(output), contextlib.redirect_stderr(errors):
            with self.assertRaises(SystemExit) as stopped:
                main()
        self.assertEqual(stopped.exception.code, 130)
        load.assert_called_once_with(Path("batch.hex"))
        for board in boards:
            board.open_path.assert_called_once_with(path.encode())
            board.close.assert_called_once()
            self.assertEqual(board.messages.count(b"\x03\x00\x00\x5a\xa5"), 1)
        self.assertEqual(boards[0].messages[-1], b"\xff")
        self.assertEqual(boards[1].messages[-1][0], 0x22)
        self.assertEqual(boards[2].messages[-1], b"\xff")
        self.assertIn("写入完成 2 次，失败 1 次", output.getvalue())
        self.assertIn("0xFF0000", errors.getvalue())

    def flash_mock(self, handle):
        isp = UsbIsp.__new__(UsbIsp)
        isp.handle = handle
        with contextlib.redirect_stdout(io.StringIO()):
            isp.flash(bytes(range(129)))

    def test_write_and_restart_order(self):
        handle = FakeHid()
        self.flash_mock(handle)
        self.assertEqual([message[0] for message in handle.messages], [0, 1, 5, 3, 0x22, 0x02, 0x02, 0x07, 0xFF])
        self.assertEqual(handle.messages[4], b"\x22\x00\x00\x5a\xa5" + bytes(range(64)))
        self.assertEqual(handle.messages[5], b"\x02\x00\x40\x5a\xa5" + bytes(range(64, 128)))
        self.assertEqual(handle.messages[6], b"\x02\x00\x80\x5a\xa5\x80" + b"\xff" * 63)
        self.assertEqual(handle.messages[7], b"\x07\x00\x00\x5a\xa5")

    def test_bad_chip_or_missing_factory_trim_never_erases(self):
        for handle in (FakeHid(chip=0xF784), FakeHid(clock=0xffffffff, trim=0xff)):
            with self.assertRaises(ValueError):
                self.flash_mock(handle)
            self.assertEqual(handle.messages, [b"\0\0"])

    def test_unset_or_different_clock_uses_the_factory_trim_and_reported_options(self):
        for clock in (0, 0xffffffff, 22_118_400):
            with self.subTest(clock=clock):
                handle = FakeHid(clock=clock, trim=0x51)
                self.flash_mock(handle)
                self.assertEqual([message[0] for message in handle.messages],
                                 [0, 1, 5, 3, 0x22, 0x02, 0x02, 0x04, 0x07, 0xFF])
                self.assertEqual(handle.messages[7], bytes.fromhex(
                    "04 00 00 5a a5"
                    " ff ff ff 00 ff ff 00 ff ff ff ff ff ff ff ff ff"
                    " ff ff ff ff ff ff 00 ff 01 6e 36 00 51 20 01 ff"
                    " ff ff ff 3e bf ed f5 00"
                ))

    def test_bad_irc_ack_never_restarts(self):
        class BadIrc(FakeHid):
            def read(self, size, timeout):
                if self.messages[-1][0] == 0x04:
                    return hid_reply(b"\x04\x46")
                return super().read(size, timeout)

        handle = BadIrc(clock=0xffffffff)
        with self.assertRaisesRegex(ValueError, "24 MHz IRC 写入应答错误"):
            self.flash_mock(handle)
        self.assertEqual(handle.messages[-1][0], 0x04)

    def test_bad_write_ack_never_restarts(self):
        handle = FakeHid(fail_write=True)
        with self.assertRaisesRegex(ValueError, "0xFF0000"):
            self.flash_mock(handle)
        self.assertEqual([message[0] for message in handle.messages], [0, 1, 5, 3, 0x22])

    def test_bad_finish_ack_never_restarts(self):
        class BadFinish(FakeHid):
            def read(self, size, timeout):
                if self.messages[-1][0] == 0x07:
                    return hid_reply(b"\x07\x46")
                return super().read(size, timeout)

        handle = BadFinish()
        with self.assertRaisesRegex(ValueError, "写入完成应答错误"):
            self.flash_mock(handle)
        self.assertEqual(handle.messages[-1][0], 0x07)


if __name__ == "__main__":
    unittest.main()
