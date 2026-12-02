#!/usr/bin/env python3
"""Run real V2.1 status methods with a deterministic host LVGL/audio fixture.

Only SDK/LVGL dependencies are stubbed. Each run extracts the current production
method bodies (including destructors) and includes the real shared helper.
No ESP-IDF build, firmware configuration changes or hardware access is needed.
Run: python3 main/boards/one-g-s3cam-4g-v2.1/tests/test_status.py
"""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

TESTS = Path(__file__).resolve().parent
BOARD = TESTS.parent
METHODS = [
    ("void", "SetStatus", "const char* status"),
    ("void", "UpdateStatusVisibility", ""),
    ("void", "StatusTimeoutCb", "lv_timer_t* timer"),
    ("void", "SetChatMessage", "const char* role, const char* content"),
    ("void", "SetChatTextEnabled", "bool enabled"),
    ("bool", "IsChatTextEnabled", ""),
    ("void", "ShowNotification", "const char* notification, int duration_ms"),
    ("void", "NotificationTimeoutCb", "lv_timer_t* timer"),
    ("void", "MessageTimeoutCb", "lv_timer_t* timer"),
    ("void", "SetTheme", "Theme* theme"),
]


def method_source(path, signature):
    source = path.read_text()
    marker = signature + " {"
    if source.count(marker) != 1:
        raise ValueError(f"Expected one production method: {signature}")
    start = source.index(marker)
    end = source.index("\n}", start) + 2
    line = source.count("\n", 0, start) + 1
    return f'#line {line} "{path}"\n{source[start:end]}\n'


class StatusRegression(unittest.TestCase):
    def test_production_methods_and_shared_helper(self):
        with tempfile.TemporaryDirectory(prefix="one-g-status-host-") as temporary:
            tmp = Path(temporary)
            (tmp / "assets").mkdir()
            for header in ("lvgl.h", "application.h", "assets/lang_config.h"):
                (tmp / header).write_text('#include "status_fixture.h"\n')
            methods = []
            for name, filename in (
                ("OneGMaterialEyeDisplay", "one_g_material_eye_display.cc"),
                ("OneGEyeDisplay", "one_g_eye_display.cc"),
            ):
                path = BOARD / filename
                methods.append(method_source(path, f"{name}::~{name}()"))
                for result, method, parameters in METHODS:
                    methods.append(method_source(path, f"{result} {name}::{method}({parameters})"))
                if name == "OneGEyeDisplay":
                    methods.append(method_source(path, f"void {name}::HideMessageShowFace()"))
            (tmp / "production_methods.inc").write_text("\n".join(methods))
            executable = tmp / "status-test"
            subprocess.run([
                os.environ.get("CXX", "g++"), "-std=c++17", "-Wall", "-Wextra",
                "-Werror", "-pedantic", "-fsanitize=undefined", "-I", str(tmp),
                "-I", str(TESTS), "-I", str(BOARD),
                str(TESTS / "status_host_test.cc"), "-o", str(executable),
            ], check=True, timeout=60)
            subprocess.run([str(executable)], check=True, timeout=10)


if __name__ == "__main__":
    unittest.main(verbosity=2)
