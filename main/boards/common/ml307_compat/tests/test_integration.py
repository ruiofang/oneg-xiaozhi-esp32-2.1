#!/usr/bin/env python3
"""Check the shared recovery CMake hook and the V2.1 console guard on host.

Only temporary projects are configured; no firmware build or hardware access.
Run: python3 -m unittest discover -s main/boards/common/ml307_compat/tests -v
"""
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

COMPAT = Path(__file__).resolve().parents[1]
ROOT = Path(__file__).resolve().parents[5]
UPSTREAM = ROOT / "managed_components/78__esp-ml307/src/at_uart.cc"
BOARDS = {
    "one-g-s3cam-4g-v2.1": "CONFIG_BOARD_TYPE_ONE_G_S3CAM_4G_V2_1",
}


class SharedIntegrationRegression(unittest.TestCase):
    def configure_fixture(self, directory, board_option):
        """Use the real hook with a separate project's IDF-style component."""
        project = directory / "project"
        modem = project / "modem"
        (modem / "src").mkdir(parents=True)
        original = UPSTREAM.read_bytes()
        (modem / "src/at_uart.cc").write_bytes(original)
        for name in ("before", "after"):
            (modem / f"src/{name}.cc").write_text(f"void {name}() {{}}\n")
        (modem / "CMakeLists.txt").write_text(
            "add_library(mock_modem OBJECT "
            "src/before.cc src/at_uart.cc src/after.cc)\n")
        # The fixture project is outside the repository. Resolving compat files
        # against PROJECT_SOURCE_DIR would therefore fail this integration check.
        (project / "CMakeLists.txt").write_text(f'''
cmake_minimum_required(VERSION 3.16)
project(ml307_shared_hook LANGUAGES CXX)
add_subdirectory(modem)
set({board_option} ON)
function(idf_component_get_property output component property)
    if(NOT component STREQUAL "78__esp-ml307")
        message(FATAL_ERROR "Unexpected component: ${{component}}")
    endif()
    if(property STREQUAL "COMPONENT_LIB")
        set(${{output}} mock_modem PARENT_SCOPE)
    elseif(property STREQUAL "COMPONENT_DIR")
        set(${{output}} "${{PROJECT_SOURCE_DIR}}/modem" PARENT_SCOPE)
    else()
        message(FATAL_ERROR "Unexpected component property: ${{property}}")
    endif()
    set_property(GLOBAL APPEND PROPERTY mock_idf_calls "component")
endfunction()
function(idf_build_get_property output property)
    if(NOT property STREQUAL "PYTHON")
        message(FATAL_ERROR "Unexpected build property: ${{property}}")
    endif()
    set(${{output}} [==[{sys.executable}]==] PARENT_SCOPE)
    set_property(GLOBAL APPEND PROPERTY mock_idf_calls "build")
endfunction()
include([==[{COMPAT / 'apply.cmake'}]==])
get_target_property(sources mock_modem SOURCES)
string(REPLACE ";" "\\n" sources "${{sources}}")
file(WRITE "${{CMAKE_BINARY_DIR}}/sources.txt" "${{sources}}\\n")
get_property(calls GLOBAL PROPERTY mock_idf_calls)
file(WRITE "${{CMAKE_BINARY_DIR}}/calls.txt" "${{calls}}")
''')
        before = {path.relative_to(modem): path.read_bytes()
                  for path in modem.rglob("*") if path.is_file()}
        build = directory / "build"
        result = subprocess.run(
            ["cmake", "-S", str(project), "-B", str(build)],
            text=True, capture_output=True, timeout=60)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        after = {path.relative_to(modem): path.read_bytes()
                 for path in modem.rglob("*") if path.is_file()}
        self.assertEqual(after, before, "The component inputs must remain unchanged")
        self.assertEqual(UPSTREAM.read_bytes(), original)
        return build

    def test_v21_replace_only_uart_source(self):
        for board, option in BOARDS.items():
            with self.subTest(board=board), tempfile.TemporaryDirectory(
                    prefix="ml307-shared-") as tmp:
                build = self.configure_fixture(Path(tmp), option)
                generated = build / "one_g_ml307_compat/at_uart.cc"
                self.assertEqual((build / "sources.txt").read_text().splitlines(),
                                 ["src/before.cc", str(generated), "src/after.cc"])
                self.assertEqual((build / "calls.txt").read_text(),
                                 "component;component;build")
                self.assertIn("kAtProbeTimeoutsMs[] = {50, 200, 200}",
                              generated.read_text())

    def test_unrelated_board_leaves_original_component(self):
        with tempfile.TemporaryDirectory(prefix="ml307-unrelated-") as tmp:
            build = self.configure_fixture(Path(tmp), "CONFIG_BOARD_TYPE_OTHER")
            self.assertEqual((build / "sources.txt").read_text().splitlines(),
                             ["src/before.cc", "src/at_uart.cc", "src/after.cc"])
            self.assertEqual((build / "calls.txt").read_text(), "")
            self.assertFalse((build / "one_g_ml307_compat").exists())

    def test_v21_console_configuration(self):
        cases = [
            ("usb", {"CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG": 1}, True),
            ("none", {"CONFIG_ESP_CONSOLE_NONE": 1}, True),
            ("default_uart0", {"CONFIG_ESP_CONSOLE_UART_DEFAULT": 1}, False),
            ("uart1_other_pins", {"CONFIG_ESP_CONSOLE_UART_CUSTOM": 1,
                                  "CONFIG_ESP_CONSOLE_UART_NUM": 1,
                                  "CONFIG_ESP_CONSOLE_UART_TX_GPIO": 19,
                                  "CONFIG_ESP_CONSOLE_UART_RX_GPIO": 20}, False),
            ("uart0_other_pins", {"CONFIG_ESP_CONSOLE_UART_CUSTOM": 1,
                                  "CONFIG_ESP_CONSOLE_UART_NUM": 0,
                                  "CONFIG_ESP_CONSOLE_UART_TX_GPIO": 19,
                                  "CONFIG_ESP_CONSOLE_UART_RX_GPIO": 20}, True),
        ]
        # Either modem pin is unsafe as console TX or RX, independently of the
        # selected UART peripheral; checking only the default mapping misses this.
        for signal in ("TX", "RX"):
            for pin in (43, 44):
                definitions = {"CONFIG_ESP_CONSOLE_UART_CUSTOM": 1,
                               "CONFIG_ESP_CONSOLE_UART_NUM": 0,
                               "CONFIG_ESP_CONSOLE_UART_TX_GPIO": 19,
                               "CONFIG_ESP_CONSOLE_UART_RX_GPIO": 20}
                definitions[f"CONFIG_ESP_CONSOLE_UART_{signal}_GPIO"] = pin
                cases.append((f"uart0_{signal.lower()}{pin}", definitions, False))
        with tempfile.TemporaryDirectory(prefix="ml307-console-") as tmp:
            stubs = Path(tmp)
            (stubs / "driver").mkdir()
            (stubs / "driver/gpio.h").write_text("")
            for board in BOARDS:
                for name, definitions, allowed in cases:
                    with self.subTest(board=board, console=name):
                        (stubs / "sdkconfig.h").write_text("".join(
                            f"#define {key} {value}\n"
                            for key, value in definitions.items()))
                        result = subprocess.run([
                            os.environ.get("CXX", "g++"), "-E", "-x", "c++",
                            "-I", str(stubs), "-I", str(ROOT / "main/boards/common"),
                            str(ROOT / "main/boards" / board / "config.h"),
                        ], text=True, capture_output=True, timeout=10)
                        if allowed:
                            self.assertEqual(result.returncode, 0, result.stderr)
                        else:
                            self.assertNotEqual(result.returncode, 0)
                            self.assertIn("console conflicts with ML307", result.stderr)


if __name__ == "__main__":
    unittest.main(verbosity=2)
