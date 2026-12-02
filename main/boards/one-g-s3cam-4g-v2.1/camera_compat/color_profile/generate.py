#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Generate an isolated GC2145 driver with only the SVGA AWB/CC blocks replaced.

The original register table resets the sensor before applying the new profile.
An after-init overlay would leave old indirect AWB entries and omitted direct
parameters behind. No managed component or installed ESP-IDF file is changed.
"""

import argparse
import hashlib
from pathlib import Path
import re
import sys


SOURCE_SHA256 = {
    "gc2145.c": "db8a209d4079b573d09fb5b10f9c848c9b2cee1d2c821d56c5f86afd689507c0",
    "private_include/gc2145_settings.h": "67afa774150b9fba9949688947e80f971ef68d80366c93dd15465110e436aec9",
}
PROFILE_SHA256 = {
    "awb": "5342eab2349570268cef77002035d494cb42b36e700131579276eaaa05fb1e6b",
    "cc": "2b6879bf5ce3f9441a5e24d6e016759fdebe77911e44b548b10c7d4daa763d10",
}
PROFILE_COUNTS = {"awb": 197, "cc": 21}
TABLE = b"static const gc2145_reginfo_t gc2145_DVP_8bit_20Minput_800x600_rgb565_20fps[] = {\n"
MARKERS = (b"    /*AWB*/\n", b"    /*CC*/\n", b"    /*ABS*/\n")
REGEX = re.compile(rb"\{\s*(0x[0-9a-f]+)\s*,\s*(0x[0-9a-f]+)\s*\},", re.I)


def checked_bytes(path, expected_hash):
    data = path.read_bytes()
    actual = hashlib.sha256(data).hexdigest()
    if actual != expected_hash:
        raise ValueError(f"SHA256 mismatch for {path}: expected {expected_hash}, got {actual}; review the component/profile version before updating this patch")
    return data


def register_writes(data):
    # Comments may contain hexadecimal addresses but never constitute writes.
    plain = re.sub(rb"/\*.*?\*/|//[^\n]*", b"", data, flags=re.S)
    return [(int(a, 16), int(b, 16)) for a, b in REGEX.findall(plain)]


def profile_bytes(profile_dir):
    result = {}
    for name, expected in PROFILE_SHA256.items():
        data = checked_bytes(profile_dir / f"gc2145_reference_{name}.inc", expected)
        writes = register_writes(data)
        if len(writes) != PROFILE_COUNTS[name]:
            raise ValueError(f"{name}: unexpected reference write count")
        if writes[0] != (0xfe, 1 if name == "awb" else 2) or writes[-1] != (0xfe, 0):
            raise ValueError(f"{name}: invalid reference bank boundaries")
        result[name] = data
    return result


def block_bounds(settings):
    """Locate only the first AWB and CC blocks inside the exact DVP SVGA table."""
    if settings.count(TABLE) != 1:
        raise ValueError("expected exactly one GC2145 DVP RGB565 SVGA table")
    start = settings.index(TABLE) + len(TABLE)
    end = settings.index(b"\n};", start)
    table = settings[start:end]
    if table.count(MARKERS[1]) != 1 or table.count(MARKERS[2]) != 1:
        raise ValueError("SVGA CC/ABS block boundary is missing or duplicated")
    # Later AWB sections set resolution-specific sample windows and must survive.
    awb = settings.index(MARKERS[0], start, end) + len(MARKERS[0])
    cc_marker = settings.index(MARKERS[1], awb, end)
    cc = cc_marker + len(MARKERS[1])
    stop = settings.index(MARKERS[2], cc, end)
    return awb, cc_marker, cc, stop


def patch_settings(settings, profiles):
    awb, cc_marker, cc, stop = block_bounds(settings)
    return (settings[:awb] + profiles["awb"] + settings[cc_marker:cc]
            + profiles["cc"] + settings[stop:])


def write_if_changed(path, data):
    if path.exists() and path.read_bytes() == data:
        return
    temporary = path.with_suffix(path.suffix + ".tmp")
    temporary.write_bytes(data)
    temporary.replace(path)


def generate(component_dir, output_dir, profile_dir):
    component_dir, output_dir = component_dir.resolve(), output_dir.resolve()
    if output_dir == component_dir or component_dir in output_dir.parents:
        raise ValueError("output must be outside the managed sensor component")
    sensor_dir = component_dir / "sensors/gc2145"
    source = checked_bytes(sensor_dir / "gc2145.c", SOURCE_SHA256["gc2145.c"])
    settings = checked_bytes(sensor_dir / "private_include/gc2145_settings.h",
                             SOURCE_SHA256["private_include/gc2145_settings.h"])
    if source.count(b'#include "gc2145_settings.h"') != 1:
        raise ValueError("expected a single local GC2145 settings include")
    profiles = profile_bytes(profile_dir)
    patched = patch_settings(settings, profiles)
    output_dir.mkdir(parents=True, exist_ok=True)
    # Quote-include lookup finds this header beside the unchanged copied driver.
    write_if_changed(output_dir / "gc2145_settings.h", patched)
    write_if_changed(output_dir / "gc2145.c", source)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--component-dir", type=Path, required=True)
    parser.add_argument("--output-dir", type=Path, required=True)
    args = parser.parse_args()
    try:
        generate(args.component_dir, args.output_dir, Path(__file__).parent)
    except (OSError, ValueError) as error:
        print(f"ONE-G GC2145 color profile: {error}", file=sys.stderr)
        return 1
    print("ONE-G GC2145 color profile: esp_cam_sensor 1.5.2 SVGA AWB/CC replaced; 218 reference writes, all other source bytes preserved")
    return 0


if __name__ == "__main__":
    sys.exit(main())
