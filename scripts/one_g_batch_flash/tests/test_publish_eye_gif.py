"""Exercise release packaging and archival in disposable directories."""
from pathlib import Path
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import publish_eye_gif as publisher  # noqa: E402


class PublishTest(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory(prefix="ONE-G 发布测试 ")
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name) / "DIY_TOOL"
        self.old = self.root / "ONE-G-GIF-v1.9.9"
        self.old.mkdir(parents=True)
        (self.old / "自定义文件").write_bytes(b"original")
        self.stage = self.root.parent / "ONE-G-GIF-v1.10.0"
        for _, relative, launcher, editor, _ in publisher.PACKAGES:
            folder = self.stage / relative
            (folder / editor).parent.mkdir(parents=True)
            (folder / launcher).write_bytes(b"test")
            (folder / editor).write_text(
                '<title>ONE-G 猫眼 GIF v1.10.0</title><time datetime="2026-12-28">', encoding="utf-8")

    def test_archive_only_older_gif_and_keep_existing_backup(self):
        history = self.root / "历史备份"
        previous = history / self.old.name
        previous.mkdir(parents=True)
        stc = self.root / "ONE-G-STC-Upgrade-Windows"
        stc.mkdir()
        link = self.root / "ONE-G-GIF-v0.0.3"
        link.symlink_to(stc, target_is_directory=True)
        current = publisher.publish(self.root, self.stage)
        self.assertEqual(current, self.root / self.stage.name)
        self.assertEqual(publisher.publish(self.root), current)
        self.assertFalse(self.old.exists())
        self.assertTrue(previous.is_dir() and not list(previous.iterdir()))
        self.assertEqual((history / (self.old.name + "-2") / "自定义文件").read_bytes(), b"original")
        self.assertTrue(stc.is_dir() and link.is_symlink())
        self.assertEqual(len(list((current / "压缩包").iterdir())), 4)

    def test_corrupt_release_keeps_installed_version(self):
        publisher.package(self.stage)
        next((self.stage / "压缩包").glob("*.zip")).write_bytes(b"bad")
        with self.assertRaisesRegex(ValueError, "校验失败"):
            publisher.publish(self.root, self.stage)
        self.assertTrue(self.stage.exists() and self.old.exists())
        self.assertFalse((self.root / "历史备份").exists())

    def test_incomplete_and_older_releases_do_not_replace_current(self):
        (self.stage / "ONE-G-GIF-USB/eye_gif_usb.py").unlink()
        with self.assertRaises(ValueError):
            publisher.publish(self.root, self.stage)
        newer = self.root / "ONE-G-GIF-v2.0.0"
        newer.mkdir()
        with self.assertRaisesRegex(ValueError, "更高版本"):
            publisher.publish(self.root, self.stage)
        self.assertTrue(self.old.is_dir() and newer.is_dir())
