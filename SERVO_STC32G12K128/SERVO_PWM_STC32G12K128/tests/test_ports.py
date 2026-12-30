"""Host tests of the shared UART4/CDC protocol and the SDCC WS2812 timing path."""
import ctypes as c
from itertools import product
import json
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import unittest

PROJECT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(PROJECT))
from native import build


class PortTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(cls.tmp.cleanup)
        path = Path(cls.tmp.name)
        (path / "wrapper.c").write_text("""
#include "servo_protocol.h"
static ServoSettings settings = {{1500,1500,1500,1500},0,0,0,
    {RGB_DEFAULTS, RGB_DEFAULTS, RGB_DEFAULTS, RGB_DEFAULTS}, 0, 0, 0, {0,0,0,0}, {0,0,0,0}, 0};
int request(const unsigned char *data, unsigned char len, char *out, unsigned char levels) {
    ServoUpdate update;
    unsigned char size = servo_process_request(&settings, data, len, out, levels, &update);
    return update.kind * 256 + size;
}
""")
        subprocess.run(["cc", "-std=c99", "-Wall", "-Wextra", "-Werror", "-shared", "-fPIC",
                        "-I", PROJECT, PROJECT / "servo_protocol.c", path / "wrapper.c",
                        "-o", path / "ports.so"], check=True)
        cls.request = c.CDLL(str(path / "ports.so")).request
        cls.sample = c.CDLL(str(path / "ports.so")).servo_sample_inputs
        cls.sample.argtypes = [c.c_void_p, c.c_ubyte, c.c_ubyte, c.c_char_p]
        cls.sample.restype = c.c_ubyte
        cls.request.argtypes = [c.c_char_p, c.c_ubyte, c.c_char_p, c.c_ubyte]

    def exchange(self, data, levels=0, error=None, kind=0):
        raw = data if isinstance(data, bytes) else json.dumps({"id": 65535, **data}).encode()
        out = c.create_string_buffer(130)
        action, size = divmod(self.request(raw, len(raw), out, levels), 256)
        self.assertLessEqual(size, 128)
        self.assertEqual(out.raw[size - 1:size + 1], b"\n\0")
        reply = json.loads(out.raw[:size])
        self.assertEqual(action, kind, reply)
        self.assertEqual(reply.get("error"), error)
        self.assertEqual(reply["ok"], error is None)
        if not error:
            self.assertEqual(reply["id"], 65535)
        return reply

    def setUp(self):
        self.exchange(dict(cmd="ports_set", rgb_mask=0, input_mask=0), kind=3)
        self.exchange(dict(cmd="set", enable_mask=0), kind=1)

    def test_input_edges(self):
        self.assertEqual(self.exchange(dict(cmd="info"))["io"], 1)
        state = c.create_string_buffer(16)
        out = c.create_string_buffer(114)
        for mask in range(1, 16):
            def poll(levels, edges=None):
                n = self.sample(state, mask, levels, out)
                if edges is None:
                    self.assertEqual(n, 0)
                else:
                    self.assertEqual(out.raw[n-1:n], b"\n")
                    self.assertEqual(json.loads(out.raw[:n]), dict(
                        event="io", input_mask=mask, levels=levels & mask, changed=edges))
            poll(0)
            poll(255)
            poll(255, 0)
            poll(0)
            poll(255)
            poll(0)
            poll(0, mask)
            poll(0)
            poll(255)
            poll(255, mask)
            poll(255)
        self.assertFalse(self.sample(state, 0, 0, out))

    def test_all_port_combinations(self):
        for modes in product(range(3), repeat=4):
            rgb, inputs = [sum(1 << i for i, mode in enumerate(modes) if mode == target)
                           for target in (1, 2)]
            pwm = 15 ^ (rgb | inputs)
            self.exchange(dict(cmd="ports_set", rgb_mask=0, input_mask=0), kind=3)
            self.exchange(dict(cmd="set", enable_mask=15), kind=1)
            result = self.exchange(dict(cmd="ports_set", rgb_mask=rgb, input_mask=inputs), kind=3)
            self.assertEqual(result["enable_mask"], pwm)
            for sample in (0, 5, 10, 255):
                result = self.exchange(dict(cmd="ports_get"), levels=sample)
                self.assertEqual(result["levels"], inputs & sample)
                self.assertEqual((result["rgb_mask"], result["input_mask"]), (rgb, inputs))
            for ch, mode in enumerate(modes, 1):
                if mode == 0:
                    self.exchange({"cmd": "set", f"ch{ch}_us": 1000 + ch}, kind=1)
                else:
                    self.exchange({"cmd": "set", f"ch{ch}_us": 1500}, error="wrong_mode")
                    self.exchange(dict(cmd="set", enable_mask=1 << (ch-1)), error="wrong_mode")
                if mode != 1:
                    self.exchange(dict(cmd="rgb_set", channel=ch, r=255), error="wrong_mode")
                else:
                    self.exchange(dict(cmd="rgb_set", channel=ch, r=ch, g=255, b=0,
                                       count=60, brightness=100), kind=2)
            for ch, mode in enumerate(modes, 1):
                if mode == 1:
                    self.assertEqual(self.exchange(dict(cmd="rgb_get", channel=ch))["r"], ch)
            self.assertEqual(self.exchange(dict(cmd="get"))["enable_mask"], pwm)
            restored = self.exchange(dict(cmd="ports_set", rgb_mask=0, input_mask=0), kind=3)
            self.assertEqual(restored["enable_mask"], pwm)

    def test_atomic_validation_and_legacy_frames(self):
        get = dict(cmd="get")
        before = self.exchange(get)
        self.assertEqual(set(before), {"id", "ok", "enable_mask", *(f"ch{i}_us" for i in range(1,5))})
        self.exchange(dict(cmd="ports_set", rgb_mask=8, input_mask=4), kind=3)
        self.exchange(dict(cmd="ports_set", rgb_mask=3, input_mask=2), error="invalid_value")
        self.exchange(dict(cmd="ports_set", rgb_mask=16, input_mask=2), error="invalid_value")
        self.exchange(dict(cmd="set", ch1_us=2300, ch3_us=600), error="wrong_mode")
        self.exchange(dict(cmd="set", ch1_us=700, b=0), error="invalid_request")
        self.assertEqual(self.exchange(get), before)
        rgb = dict(cmd="rgb_set", channel=4, r=255, g=65, b=20, brightness=15, count=1)
        light = self.exchange(rgb, kind=2)
        for key, value in (("r", 256), ("brightness", 101), ("count", 61), ("count", 0),
                           ("channel", 0), ("channel", 5), ("b", -1), ("r", 65536)):
            self.exchange({**rgb, "g": 9, key: value}, error="invalid_value")
        self.exchange({**rgb, "enable_mask": 0}, error="invalid_request")
        self.exchange(b'{"id":3,"cmd":"rgb_set","channel":4,"b":1,"b":2}', error="invalid_request")
        self.exchange(b"x" * 193, error="frame_too_long")
        self.assertEqual(self.exchange(dict(cmd="rgb_get", channel=4)), light)
        off = self.exchange(dict(cmd="rgb_set", channel=4, brightness=0), kind=2)
        self.assertEqual(off, {**light, "brightness": 0})

    def test_effect_ranges_legacy_and_mode_reset(self):
        self.assertEqual(self.exchange(dict(cmd="info"))["max_effect"], 3)
        self.exchange(dict(cmd="ports_set", rgb_mask=15, input_mask=0), kind=3)
        for ch in range(1, 5):
            set_light = dict(cmd="rgb_set", channel=ch)
            read = dict(cmd="rgb_get", channel=ch)
            preset = self.exchange(read)
            self.assertEqual((preset["effect"],preset["brightness"],preset["count"]), (1,30,60))
            bright = self.exchange({**set_light, "r": 255, "g": 255, "b": 255, "brightness": 100,
                                    "count": 60, "effect": 1}, kind=2)
            self.assertEqual(bright["effect"], 1)
            self.assertEqual(self.exchange(read), bright)
            for effect in [-1, 4, 256, 65535, 65536]:
                self.exchange({**set_light, "r": 5, "effect": effect}, error="invalid_value")
            self.exchange({**read, "effect": 1}, error="invalid_request")
            self.exchange(dict(cmd="set", effect=1, enable_mask=0), error="invalid_request")
            self.assertEqual(self.exchange(read), bright)
            self.assertEqual(self.exchange({**set_light, "effect": 2}, kind=2), {**bright, "effect": 2})
            self.assertEqual(self.exchange({**set_light, "brightness": 0}, kind=2)["effect"], 2)
            self.assertEqual(self.exchange({**set_light, "r": 42}, kind=2)["effect"], 0)
            self.exchange({**set_light, "effect": ch % 3}, kind=2)
        self.exchange(dict(cmd="ports_set", rgb_mask=14, input_mask=1), kind=3)
        self.exchange(dict(cmd="ports_set", rgb_mask=15, input_mask=0), kind=3)
        self.assertEqual([self.exchange(dict(cmd="rgb_get", channel=i))["effect"]
                          for i in range(1, 5)], [1, 2, 0, 1])

    def test_custom_time_validation_and_maximum_reply(self):
        info = self.exchange(dict(cmd="info"))
        self.assertEqual((info["build"],info["io"]), ("20261229-vib1",1))
        self.exchange(dict(cmd="ports_set", input_mask=0, rgb_mask=15), kind=3)
        for ch in range(1,5):
            get = dict(cmd="rgb_get", channel=ch)
            set_ = dict(cmd="rgb_set", channel=ch)
            on = dict(r=255, g=255, b=255, brightness=100, count=60, effect=3)
            self.assertEqual(self.exchange({**set_, **on}, kind=2)["on_ms"], 500)
            both = dict(on_ms=30000, off_ms=30000)
            result = self.exchange({**set_, **on, **both}, kind=2)
            self.assertEqual(result,dict(id=65535,ok=True,channel=ch,**on,**both))
            self.assertEqual(len(json.dumps(result,separators=(",",":")))+1,127)
            for first, second in [(0,500), (500,99), (100,399), (30001,500), (65535,65535), (-1,800)]:
                self.exchange(dict(**set_, effect=2,r=1,on_ms=first,off_ms=second),error="invalid_value")
            for change in (dict(on_ms=100),dict(off_ms=300),dict(**both,effect=0),dict(**both,effect=1)):
                self.exchange(dict(**set_,**change),error="invalid_request")
            self.exchange(dict(**get,**both), error="invalid_request")
            self.assertEqual(self.exchange(get),result)
            result = self.exchange(dict(**set_,on_ms=101,off_ms=399),kind=2)
            self.assertEqual([result[k] for k in ("effect","on_ms","off_ms")],[3,101,399])
            self.assertEqual(self.exchange(dict(**set_,brightness=0),kind=2),{**result,"brightness":0})
            self.assertNotIn("on_ms",self.exchange(dict(**set_,effect=1),kind=2))
            self.exchange(dict(**set_,**both),error="invalid_request")
        self.exchange(dict(cmd="ports_set", input_mask=0, rgb_mask=0, **both),error="invalid_request")


@unittest.skipUnless(build.LOCAL_SDCC.is_file(), "local SDCC MCS-251 required for assembly check")
class TimingTest(unittest.TestCase):
    def test_mcs251_byte_fields(self):
        # GCC host tests cannot reproduce the SDCC mcs251 high-byte load.
        # Check the actual target assembly for each direct array conversion.
        with tempfile.TemporaryDirectory() as tmp:
            build.stage_sources(Path(tmp))
            subprocess.run([build.LOCAL_SDCC, *build.PORT, "-c", "servo_protocol.c"],
                           cwd=tmp, check=True, capture_output=True)
            asm = (Path(tmp) / "servo_protocol.asm").read_text()
        helper = asm.split("_field_byte:", 1)[1].split("eret", 1)[0]
        self.assertRegex(helper, r"_field_byte_value_\w+ \+ 1\) >> 16\)\s+mov\s+a,@dpx\s+mov\s+dpl,a")
        self.assertEqual(len(re.findall(r"ecall\s+_field_byte\b", asm)), 13)  # includes vib_mask and vibration ticks
        # Unlike the 8-bit fields, each stage must retain both bytes on MCS-251.
        for key in ("on_ms", "off_ms"):
            block = asm.split(f"rgb->{key} = values[FIELD_{key.upper()}];", 1)[1].split(";\tservo_protocol.c:", 1)[0]
            self.assertEqual(len(re.findall(r"ecall\s+__gptrput\b", block)), 2)
            self.assertRegex(block, r"ecall\s+__gptrput\s+inc\s+dpx")
        for field in ("ENABLE", "R", "G", "B", "BRIGHTNESS", "COUNT", "RGB_MASK", "INPUT_MASK", "EFFECT"):
            block = asm.split(f"field_byte(values[FIELD_{field}]);", 1)[1].split("ecall\t_field_byte", 1)[0]
            self.assertRegex(block, r"_parse_request_values_\w+ \+ 0x\w+\) >> 16\)")
            self.assertRegex(block, r"inc\s+dpx\s+mov\s+a,@dpx\s+mov\s+dpl,a")

    def test_stream_each_grb_byte(self):
        with tempfile.TemporaryDirectory() as tmp:
            build.stage_sources(Path(tmp))
            subprocess.run([build.LOCAL_SDCC, *build.PORT, "-c", "main.c"], cwd=tmp,
                           check=True, capture_output=True)
            assembly = (Path(tmp) / "main.asm").read_text()
        # At 24 MHz and WTST=0 each bit lasts 30 clocks (8 or 16 high).
        # Check every instruction, not just the source-level macro counts.
        for pin in ("P20", "P21", "P22", "P23"):
            func = assembly.split("_ws_strip_" + pin + ":", 1)[1].split(";\tnaked function: no epilogue", 1)[0]
            code = [re.sub(r"\s+", " ", line.strip()) for line in func.splitlines()
                    if line.strip() and not line.strip().startswith(";")]
            expected = ["mov b,dpl", "mov dptr,#_ws_grb", "mov dpxl,#(_ws_grb >> 16)",
                        "00010$:", "movx a,@dptr", "inc dptr"]
            for bit in range(7, -1, -1):
                expected.extend(["setb _" + pin] + ["nop"] * 6 + ["rlc a", "mov _" + pin + ",c"] +
                                ["nop"] * 7 + ["clr _" + pin] + ["nop"] * (13 if bit else 1))
            # The last low interval includes polling UART, branching and the
            # next MOVX+INC. 1 NOP + 5 non-taken/ordinary + 3 + 3 + 1 = 13.
            expected.extend(["mov a,_S4CON", "jb acc.0,00011$", "dec b", "mov a,b",
                             "jz 00012$", "ejmp 00010$", "00011$:", "mov dpl,#0",
                             "eret", "00012$:", "mov dpl,#1", "eret"])
            self.assertEqual(code, expected)

    @unittest.skipUnless((PROJECT / "build/native/servo_pwm.hex").is_file(), "build the native HEX first")
    def test_linked_strip_loops(self):
        # Check the flashed instructions as well as SDCC's unlinked assembly.
        # All four MOVX streams share a frame and each EJMP must reload the
        # next byte of its own strip without resetting the pointer or length.
        import stc
        code = stc.load_image(PROJECT / "build/native/servo_pwm.hex")
        sources = set()
        for pin in range(0xa0, 0xa4):
            high = (bytes([0xd2, pin]) + bytes(6) + bytes([0x33, 0x92, pin]) +
                    bytes(7) + bytes([0xc2, pin]))
            stream = (high + bytes(13)) * 7 + high + bytes(1)
            self.assertEqual(code.count(stream), 1)
            pos = code.index(stream)
            prefix = code[pos-11:pos]
            self.assertEqual(prefix[:4], bytes.fromhex("85 82 f0 90"))
            self.assertEqual(prefix[6:], bytes.fromhex("75 84 01 e0 a3"))
            sources.add(prefix[4:6])
            loop = (stc.CODE_BASE + pos - 2).to_bytes(3, "big")
            tail = (bytes.fromhex("e5 fd 20 e0 0a 15 f0 e5 f0 60 08 8a") +
                    loop + bytes.fromhex("75 82 00 aa 75 82 01 aa"))
            self.assertTrue(code.startswith(tail, pos + len(stream)))
        self.assertEqual(len(sources), 1)


if __name__ == "__main__":
    unittest.main(verbosity=2)
