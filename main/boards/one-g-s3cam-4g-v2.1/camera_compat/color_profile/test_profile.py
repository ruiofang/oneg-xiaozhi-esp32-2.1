#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Host-only checks for the GC2145 color table and CMake target substitution.

No ESP-IDF configure, firmware build, device access, or component mutation.
"""

import hashlib
import importlib.util
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import unittest


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[4]
COMPONENT = ROOT / "managed_components/espressif__esp_cam_sensor"
SENSOR = COMPONENT / "sensors/gc2145"
spec = importlib.util.spec_from_file_location("gc2145_profile", HERE / "generate.py")
patch = importlib.util.module_from_spec(spec)
sys.dont_write_bytecode = True
spec.loader.exec_module(patch)


def run(command, **kwargs):
    result = subprocess.run(command, text=True, capture_output=True, **kwargs)
    if result.returncode:
        raise AssertionError(result.stdout + result.stderr)
    return result


class ProfileTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(prefix="one-g-color-test-")
        self.work = Path(self.temp.name)
        self.settings = (SENSOR / "private_include/gc2145_settings.h").read_bytes()
        self.profiles = patch.profile_bytes(HERE)

    def tearDown(self):
        self.temp.cleanup()

    def component_copy(self):
        component = self.work / "component"
        sensor = component / "sensors/gc2145"
        (sensor / "private_include").mkdir(parents=True)
        for name in patch.SOURCE_SHA256:
            shutil.copyfile(SENSOR / name, sensor / name)
        return component

    def test_only_two_blocks_change_and_driver_is_identical(self):
        out = self.work / "generated"
        patch.generate(COMPONENT, out, HERE)
        actual = (out / "gc2145_settings.h").read_bytes()
        a, b, c, d = patch.block_bounds(self.settings)
        x, y, z, w = patch.block_bounds(actual)
        self.assertEqual(actual[:x], self.settings[:a])
        self.assertEqual(actual[y:z], self.settings[b:c])
        self.assertEqual(actual[w:], self.settings[d:])
        self.assertEqual(actual[x:y], self.profiles["awb"])
        self.assertEqual(actual[z:w], self.profiles["cc"])
        self.assertEqual((out / "gc2145.c").read_bytes(), (SENSOR / "gc2145.c").read_bytes())
        # Idempotent generation must not touch mtime and provoke rebuilds.
        before = [f.stat().st_mtime_ns for f in sorted(out.iterdir())]
        patch.generate(COMPONENT, out, HERE)
        self.assertEqual(before, [f.stat().st_mtime_ns for f in sorted(out.iterdir())])

    def test_reference_sequence_including_indirect_lut(self):
        expected = {
            "awb": (197, "b7235372e433248f9a1f37906edf2d4feddeeae8969cef91039ed946dc644cc8"),
            "cc": (21, "bca1b702144e4754d04a529d7d07ce4c21d49b100c983d054380260749628a67"),
        }
        for name, (count, digest) in expected.items():
            writes = patch.register_writes(self.profiles[name])
            self.assertEqual(len(writes), count)
            self.assertEqual(hashlib.sha256(bytes(v for pair in writes for v in pair)).hexdigest(), digest)
        awb = patch.register_writes(self.profiles["awb"])
        indirect = [pair for pair in awb if pair[0] in (0x4c, 0x4d, 0x4e)]
        self.assertEqual(len(indirect), 52 * 3)  # Includes the intentional repeated key 01:EC.
        for offset in range(0, len(indirect), 3):
            self.assertEqual([reg for reg, _ in indirect[offset:offset + 3]], [0x4c, 0x4d, 0x4e])

    def preprocess(self, header):
        (self.work / "sdkconfig.h").write_text(
            "#define CONFIG_SOC_MIPI_CSI_SUPPORTED 1\n#define CONFIG_SOC_LCDCAM_CAM_SUPPORTED 1\n")
        result = run(["cc", "-E", "-P", "-x", "c", "-I", str(self.work),
                      "-I", str(SENSOR / "private_include"), "-I", str(SENSOR / "include"), str(header)])
        tables = {}
        for name, body in re.findall(r"static const gc2145_reginfo_t (gc2145_\w+)\[\] = \{(.*?)\n\};", result.stdout, re.S):
            tables[name] = patch.register_writes(body.encode())
        return tables

    def test_all_modes_and_final_svga_registers(self):
        # Preprocess real C tables to honor #if branches and register macros.
        out = self.work / "generated"
        patch.generate(COMPONENT, out, HERE)
        original = self.preprocess(SENSOR / "private_include/gc2145_settings.h")
        generated = self.preprocess(out / "gc2145_settings.h")
        target = "gc2145_DVP_8bit_20Minput_800x600_rgb565_20fps"
        self.assertEqual(len(original), 6)
        self.assertEqual(original.keys(), generated.keys())
        for name in original:
            if name != target:
                self.assertEqual(original[name], generated[name], name)
        def final_registers(writes):
            bank, regs = 0, {}
            for reg, value in writes:
                if reg == 0xfe:
                    bank = value
                else:
                    regs[bank, reg] = value
            return regs
        old, new = map(final_registers, (original[target], generated[target]))
        # Clock, format, crop, sample windows, gamma and LSC remain from SVGA.
        preserve = [(0, reg) for reg in (0xfa, 0x84, 0x86, *range(0x90, 0xa3), *range(0xec, 0xf0))]
        preserve += [(1, 0x74)] + [(1, reg) for reg in range(0xa1, 0xea)]
        preserve += [(2, reg) for reg in range(0x10, 0x3c)]
        for key in preserve:
            self.assertEqual(new.get(key), old.get(key), key)
        self.assertEqual(new[1, 0x74], 0)
        self.assertEqual(new[0, 0x84], 6)
        self.assertEqual(new[0, 0xfa], 0)  # Runtime FA=10 compatibility stays separate.
        self.assertEqual((new[0, 0x95] << 8) | new[0, 0x96], 600)
        self.assertEqual((new[0, 0x97] << 8) | new[0, 0x98], 800)
        for key in ((1, 0x64), (1, 0x79), (1, 0x7a), (1, 0x7b)):
            self.assertIn(key, old)
            self.assertNotIn(key, new)  # Old extra parameters must not survive.
        for key, value in { (1, 0x63): 0, (1, 0x67): 0xb2, (1, 0x68): 0xac,
                            (1, 0x73): 0, (2, 0xc1): 0x50, (2, 0xcf): 0 }.items():
            self.assertEqual(new[key], value)

    def test_quote_include_selects_generated_header_before_private_include(self):
        out = self.work / "generated"
        patch.generate(COMPONENT, out, HERE)
        include = re.findall(rb'^#include "gc2145_settings.h"$',
                             (out / "gc2145.c").read_bytes(), re.M)
        self.assertEqual(len(include), 1)
        # Use the exact include directive and the copied source directory, with
        # original private include paths still present as on the real target.
        probe = out / "include_probe.c"
        probe.write_bytes(include[0] + b"\n")
        selected = self.preprocess(probe)
        self.assertEqual(selected, self.preprocess(out / "gc2145_settings.h"))
        self.assertNotEqual(selected, self.preprocess(SENSOR / "private_include/gc2145_settings.h"))

    def test_source_hash_drift_rejected_before_output(self):
        for name in patch.SOURCE_SHA256:
            with self.subTest(name=name):
                component = self.component_copy()
                path = component / "sensors/gc2145" / name
                path.write_bytes(path.read_bytes() + b"\n")
                with self.assertRaisesRegex(ValueError, "SHA256 mismatch"):
                    patch.generate(component, self.work / "output", HERE)
                self.assertFalse((self.work / "output").exists())
                shutil.rmtree(component)

    def test_profile_hash_drift_rejected(self):
        copy = self.work / "profiles"
        shutil.copytree(HERE, copy)
        for name in patch.PROFILE_SHA256:
            path = copy / f"gc2145_reference_{name}.inc"
            original = path.read_bytes()
            path.write_bytes(original.replace(b"0xfe", b"0xfd", 1))
            with self.assertRaisesRegex(ValueError, "SHA256 mismatch"):
                patch.generate(COMPONENT, self.work / "output", copy)
            self.assertFalse((self.work / "output").exists())
            path.write_bytes(original)

    def test_boundaries_and_managed_output_rejected(self):
        with self.assertRaisesRegex(ValueError, "outside"):
            patch.generate(COMPONENT, COMPONENT / "generated", HERE)
        for broken in (
            self.settings.replace(patch.TABLE, patch.TABLE.replace(b"800x600", b"800x608")),
            self.settings + patch.TABLE,
            self.settings[:self.settings.index(patch.TABLE)] +
                self.settings[self.settings.index(patch.TABLE):].replace(b"/*CC*/", b"/*CHANGED*/", 1),
        ):
            with self.assertRaises(ValueError):
                patch.patch_settings(broken, self.profiles)

    def fake_configure(self, auto, target="esp32s3", gc=True, component_name="espressif__esp_cam_sensor",
                       source_count=1, fixed_gc=False, one_g=True):
        source = self.work / "cmake-source"
        build = self.work / "cmake-build"
        source.mkdir()
        (source / "other.c").write_text("int unrelated;\n")
        original = SENSOR / "gc2145.c"
        files = [str(original)] * source_count + [str(source / "other.c")]
        cmake = '''cmake_minimum_required(VERSION 3.16)
project(color_fixture C)
set(CONFIG_BOARD_TYPE_ONE_G_S3CAM_4G_V2_1 @ONE_G_BOARD@)
set(CONFIG_ONE_G_CAMERA_AUTO_DETECT @AUTO@)
set(CONFIG_ONE_G_CAMERA_FIXED_GC2145 @FIXED_GC@)
set(CONFIG_CAMERA_GC2145 @GC@)
set(IDF_TARGET "@TARGET@")
set(PYTHON "@PYTHON@")
function(idf_build_get_property variable property)
    set(${variable} "@NAME@" PARENT_SCOPE)
endfunction()
function(idf_component_get_property variable component property)
    if(NOT component STREQUAL "@NAME@")
        message(FATAL_ERROR "wrong sensor component")
    endif()
    if(property STREQUAL "COMPONENT_LIB")
        set(${variable} sensor_fixture PARENT_SCOPE)
    elseif(property STREQUAL "COMPONENT_DIR")
        set(${variable} "@COMPONENT@" PARENT_SCOPE)
    endif()
endfunction()
add_library(sensor_fixture STATIC @FILES@)
target_include_directories(sensor_fixture PRIVATE "@PRIVATE_INCLUDE@")
include("@HOOK@")
get_target_property(sources sensor_fixture SOURCES)
get_target_property(includes sensor_fixture INCLUDE_DIRECTORIES)
file(WRITE "${CMAKE_BINARY_DIR}/sources.txt" "${sources}")
file(WRITE "${CMAKE_BINARY_DIR}/includes.txt" "${includes}")
'''
        values = {"AUTO": "ON" if auto else "OFF", "GC": "ON" if gc else "OFF",
                  "FIXED_GC": "ON" if fixed_gc else "OFF", "ONE_G_BOARD": "ON" if one_g else "OFF",
                  "TARGET": target, "PYTHON": sys.executable, "NAME": component_name,
                  "COMPONENT": str(COMPONENT), "FILES": " ".join('"' + p + '"' for p in files),
                  "PRIVATE_INCLUDE": str(SENSOR / "private_include"), "HOOK": str(HERE.parent / "apply_color.cmake")}
        for name, value in values.items():
            cmake = cmake.replace("@" + name + "@", value)
        (source / "CMakeLists.txt").write_text(cmake)
        result = subprocess.run(["cmake", "-S", str(source), "-B", str(build)], text=True, capture_output=True)
        return result, build, original, source / "other.c"

    def test_cmake_replaces_one_source_and_retains_includes(self):
        for auto in (True, False):
            with self.subTest(auto=auto):
                result, build, original, other = self.fake_configure(auto, fixed_gc=not auto)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                self.assertEqual((build / "sources.txt").read_text().split(";"),
                                 [str(build / "one_g_camera_color/gc2145/gc2145.c"), str(other)])
                self.assertEqual((build / "includes.txt").read_text(), str(SENSOR / "private_include"))
                self.assertEqual((build / "one_g_camera_color/gc2145/gc2145.c").read_bytes(), original.read_bytes())
                shutil.rmtree(build)
                shutil.rmtree(self.work / "cmake-source")

    def test_cmake_skip_conditions(self):
        for args in ({"auto": False}, {"auto": True, "target": "esp32p4"},
                     {"auto": True, "gc": False}, {"auto": True, "one_g": False}):
            with self.subTest(**args):
                result, build, original, other = self.fake_configure(**args)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                self.assertEqual((build / "sources.txt").read_text().split(";"), [str(original), str(other)])
                self.assertFalse((build / "one_g_camera_color").exists())
                shutil.rmtree(build)
                shutil.rmtree(self.work / "cmake-source")

    def test_cmake_source_count_drift_rejected(self):
        for count in (0, 2):
            result, build, _, _ = self.fake_configure(True, source_count=count)
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("expected one original source", result.stderr)
            self.assertFalse((build / "one_g_camera_color").exists())
            shutil.rmtree(build)
            shutil.rmtree(self.work / "cmake-source")


if __name__ == "__main__":
    unittest.main(verbosity=2)
