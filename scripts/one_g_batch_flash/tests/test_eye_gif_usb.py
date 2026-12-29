"""Offline tests for V2.1 cat-eye GIF sizes and the two resource layouts."""
from pathlib import Path
import json
from tempfile import TemporaryDirectory
from types import SimpleNamespace
from contextlib import nullcontext
import struct
import sys
import unittest
from unittest.mock import patch, Mock

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import eye_gif_usb as usb  # noqa: E402


def gif(width=213, height=160, x=0, y=0):
    # One black pixel on a logical screen. A valid delta may touch its last pixel.
    return (b"GIF89a" + struct.pack("<HHBBB", width, height, 0x80, 0, 0)
            + b"\0\0\0\xff\xff\xff," + struct.pack("<HHHHB", x, y, 1, 1, 0)
            + b"\x02\x02\x44\x01\x00;")


def assets(marker=b"1", alternate=True):
    entries = {b"index.json": b'{"version":1}', b"cat_eye_neutral.gif": b"unchanged",
               b"cat_eye_happy.gif": b"primary", b"font.bin": b"font"}
    if alternate:
        entries.update({b"alt_cat_eye_neutral.gif": b"unchanged", b"alt_cat_eye_happy.gif": b"alt"})
    if marker is not None:
        entries[b"cat_eye_layout.txt"] = marker
    return {key: usb.Asset(key, value, 0, 0) for key, value in entries.items()}


def bundle(*edits):
    header = [[layout, target, len(data)] for layout, target, data in edits]
    return usb.BATCH_MAGIC + json.dumps(header).encode() + b"\n" + b"".join(e[2] for e in edits)


class EyeGifTests(unittest.TestCase):
    def test_one_batch_preserves_both_layouts_and_one_backup(self):
        original = usb.pack_assets(assets())
        edits = usb.decode_batch(bundle(("dual", "happy", gif()), ("single", "neutral", gif(160, 160))))
        chip = Mock(IS_STUB=True)
        device = SimpleNamespace(serial="AABBCCDDEEFF")
        with TemporaryDirectory() as path, patch.dict(sys.modules, esptool=SimpleNamespace(
                __version__=usb.ESPTOOL_VERSION)), patch.object(usb, "connect_usb", return_value=nullcontext(
                (chip, None))) as connect, patch.object(usb, "verify_usb_target"), patch.object(
                usb, "validate_partition_table"), patch.object(usb, "read_assets", return_value=original) as read, \
                patch.object(usb, "write_assets") as write:
            message, _ = usb.run_usb_action(device, "flash-batch", "", edits, Path(path), Mock())
            self.assertIn("2 个表情", message)
            for func in [read, write, connect, chip.watchdog_reset]:
                func.assert_called_once()
            updated = write.call_args.args[1]
            after = usb.unpack_assets(updated)
            self.assertEqual(after[b"alt_cat_eye_happy.gif"].data, gif())
            self.assertEqual(after[b"cat_eye_neutral.gif"].data, gif(160, 160))
            self.assertEqual([name for name, a in assets().items() if a != after[name]],
                             [b"cat_eye_neutral.gif", b"alt_cat_eye_happy.gif"])
            self.assertEqual((Path(path)/(device.serial+".bin")).read_bytes(), original)
            self.assertEqual(usb.replace_expressions(updated, edits), updated)
            bad = usb.decode_batch(bundle(("dual", "happy", gif()), ("single", "missing", gif())))
            with self.assertRaises(ValueError), patch.object(usb, "save_backup") as save:
                usb.run_usb_action(device, "flash-batch", "", bad, Path(path), Mock())
            save.assert_not_called()
            write.assert_called_once()

    @patch.object(usb, "scan_devices")
    def test_batch_rejected_before_discovery(self, scan):
        a = ("dual", "happy", gif())
        for invalid in (bundle(), bundle(a, a), bundle(a)[:-1], bundle(a)+b"tail",
                        bundle(a, ("single", "happy", gif()[:-3])), bundle(("other","happy",gif()))):
            with self.assertRaises(ValueError):
                usb.FlashJobs(Path(".")).start_job("flash-batch", "mock", data=invalid)
        scan.assert_not_called()
        both = usb.decode_batch(bundle(a, ("single", "happy", gif())))
        with self.assertRaises(ValueError):
            usb.replace_expressions(usb.pack_assets(assets(None, False)), both)
        with self.assertRaises(ValueError):
            original = usb.pack_assets(assets())
            with patch.object(usb, "ASSETS_CAPACITY", len(original)):
                usb.replace_expressions(original, both)

    def test_allowed_sizes_and_frame_bounds(self):
        for w, h in [(160, 160), (213, 160), (160, 213)]:
            with self.subTest(width=w, height=h):
                usb.validate_gif(gif(w, h, w - 1, h - 1))
                for invalid in (gif(w, h, w, 0), gif(w, h, 0, h), gif(w, h)[:-1]):
                    with self.assertRaises(ValueError):
                        usb.validate_gif(invalid)

    def test_screen_size_downloads_are_not_flash_inputs(self):
        for w, h in [(320, 240), (240, 320), (240, 240), (213, 213), (212, 160)]:
            with self.assertRaises(ValueError):
                usb.validate_gif(gif(w, h))

    def test_select_layout_in_both_builds(self):
        for marker in (b"1", b"0"):
            before = assets(marker)
            original = usb.pack_assets(before)
            for layout in ("single", "dual", ""):
                with self.subTest(marker=marker, layout=layout):
                    result = usb.replace_expression(original, "happy", gif(), layout)
                    after = usb.unpack_assets(result)
                    alternate = (layout == "dual" and marker == b"1") or (layout == "single" and marker == b"0")
                    target = b"alt_cat_eye_happy.gif" if alternate else b"cat_eye_happy.gif"
                    self.assertEqual(after.keys(), before.keys())
                    self.assertEqual([k for k in before if before[k] != after[k]], [target])
                    self.assertEqual(after[target].data, gif())
                    self.assertEqual(usb.replace_expression(result, "happy", gif(), layout), result)

    def test_legacy_single_bank_and_unrecognized_layouts(self):
        legacy = usb.pack_assets(assets(None, False))
        updated = usb.replace_expression(legacy, "happy", gif(), "dual")
        self.assertEqual(usb.unpack_assets(updated)[b"cat_eye_happy.gif"].data, gif())
        for before in (assets(b"?"), assets(None), assets(b"1", False)):
            with self.assertRaises(ValueError):
                usb.replace_expression(usb.pack_assets(before), "happy", gif(), "dual")

    @patch.object(usb, "scan_devices")
    def test_invalid_request_stops_before_device_discovery(self, scan):
        jobs = usb.FlashJobs(Path("."))
        for data, layout in ((gif(), "unknown"), (gif(320, 240), "dual"), (gif()[:-1], "single")):
            with self.assertRaises(ValueError):
                jobs.start_job("flash", "mock", "happy", data, layout)
        scan.assert_not_called()


if __name__ == "__main__":
    unittest.main()
