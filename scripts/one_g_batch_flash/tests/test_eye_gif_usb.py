"""Offline tests for V2.1 cat-eye GIF sizes and the two resource layouts."""
from pathlib import Path
import struct
import sys
import unittest
from unittest.mock import patch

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


class EyeGifTests(unittest.TestCase):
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
