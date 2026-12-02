#!/usr/bin/env python3
"""Run actual recovery include on host and check patching of pinned upstream.

No ESP-IDF build, serial port, modem reset or hardware access is performed.
Run: python3 main/boards/common/ml307_compat/tests/test_recovery.py
"""
import hashlib
import importlib.util
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

sys.dont_write_bytecode = True
TESTS = Path(__file__).resolve().parent
COMPAT = TESTS.parent
ROOT = Path(__file__).resolve().parents[5]
UPSTREAM = ROOT / "managed_components/78__esp-ml307/src/at_uart.cc"
spec = importlib.util.spec_from_file_location("ml307_patch_uart", COMPAT / "patch_uart.py")
patch_uart = importlib.util.module_from_spec(spec)
spec.loader.exec_module(patch_uart)


class RecoveryRegression(unittest.TestCase):
    def test_actual_recovery_functions_on_host(self):
        with tempfile.TemporaryDirectory(prefix="ml307-host-") as tmp:
            executable = Path(tmp) / "recovery-test"
            subprocess.run([
                os.environ.get("CXX", "g++"), "-std=c++17", "-Wall", "-Wextra",
                "-Werror", "-pedantic", "-fsanitize=undefined",
                str(TESTS / "recovery_host_test.cc"), "-o", str(executable),
            ], check=True, timeout=60)
            subprocess.run([str(executable)], check=True, timeout=10)

    def test_patch_real_upstream_and_preserve_original(self):
        original = UPSTREAM.read_bytes()
        self.assertEqual(hashlib.sha256(original).hexdigest(), patch_uart.UPSTREAM_SHA256)
        source = original.decode()
        recovery = (COMPAT / "at_uart_recovery.inc").read_text()
        patched = patch_uart.patch_source(source, recovery)
        for signature in patch_uart.FUNCTIONS:
            self.assertEqual(patch_uart.function_text(patched, signature),
                             patch_uart.function_text(recovery, signature))
            self.assertEqual(patched.count(signature + " {"), 1)
        self.assertEqual(patched.count("constexpr EventBits_t kUartStopRequested = BIT8;"), 1)
        # Other original methods must remain byte-for-byte present.
        for signature in ("void AtUart::Initialize()", "void AtUart::EventTask()",
                          "bool AtUart::ParseResponse()"):
            self.assertEqual(patch_uart.function_text(patched, signature),
                             patch_uart.function_text(source, signature))
        self.assertEqual(UPSTREAM.read_bytes(), original)

    def test_changed_upstream_hash_rejected(self):
        source = UPSTREAM.read_text()
        recovery = (COMPAT / "at_uart_recovery.inc").read_text()
        with self.assertRaisesRegex(ValueError, "changed; review"):
            patch_uart.patch_source(source + "\n// new upstream\n", recovery)

    def test_cli_generates_output_without_rewriting_equal_content(self):
        with tempfile.TemporaryDirectory(prefix="ml307-patch-") as tmp:
            output = Path(tmp) / "generated" / "at_uart.cc"
            command = [sys.executable, str(COMPAT / "patch_uart.py"),
                       "--source", str(UPSTREAM), "--output", str(output)]
            subprocess.run(command, check=True, timeout=10)
            before = output.read_bytes()
            # A deliberate old timestamp detects rewrites even on fast runs.
            os.utime(output, ns=(1_000_000_000, 1_000_000_000))
            subprocess.run(command, check=True, timeout=10)
            self.assertEqual(output.read_bytes(), before)
            self.assertEqual(output.stat().st_mtime_ns, 1_000_000_000)


if __name__ == "__main__":
    unittest.main(verbosity=2)
