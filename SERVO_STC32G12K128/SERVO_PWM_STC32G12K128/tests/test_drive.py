"""Run the real STC request path and PWM interrupt with RAM-backed registers."""
import ctypes
import itertools
import json
from pathlib import Path
import subprocess
import tempfile
import unittest


PROJECT = Path(__file__).resolve().parents[1]
REGISTERS = """
EA P_SW2 WTST CKCON CLKDIV P11 P1M1 P1M0 P1PU P03 P0M1 P0M0 P0PU S4CON S4BUF
P2 P2M1 P2M0 P2IE P20 P21 P22 P23 P33 P3M1 P3M0 IE2 T4T3M T4H T4L IRC48MCR
PWMB_CR1 PWMB_ENO PWMB_IER PWMB_EGR PWMB_SR1 PWMB_BKR PWMB_CCER1 PWMB_CCER2
PWMB_CCMR1 PWMB_CCMR2 PWMB_CCMR3 PWMB_CCMR4 PWMB_PS PWMB_PSCRH PWMB_PSCRL
PWMB_ARRH PWMB_ARRL PWMB_CCR5H PWMB_CCR5L PWMB_CCR6H PWMB_CCR6L
PWMB_CCR7H PWMB_CCR7L PWMB_CCR8H PWMB_CCR8L
"""
HOST = """
#define interrupt
#define PWMB_VECTOR
#define UART4_VECTOR
#define bit unsigned char
#define xdata
#define main stc_main
#include "main.c"
volatile unsigned char UsbOutBuffer[64], OutNumber, DeviceState, bUsbOutReady, bUsbInBusy;
void usb_init(void) {}
static int packet_size;
static unsigned char packet[USB_CDC_PACKET_SIZE];
void usb_OUT_done(void) { bUsbOutReady = 0; }
void USB_SendData(unsigned char *d, int n) {
    int i;
    packet_size = n;
    for (i = 0; i < n && i < (int)sizeof(packet); ++i) packet[i] = d[i];
}
int usb_exchange(const unsigned char *in, int count, int busy, unsigned char *out) {
    int i;
    DeviceState = USB_STATE_CONFIGURED;
    if (count) {
        if (count > 64 || bUsbOutReady) return -1;
        for (i = 0; i < count; ++i) UsbOutBuffer[i] = in[i];
        OutNumber = count;
        bUsbOutReady = 1;
    }
    packet_size = 0;
    bUsbInBusy = busy;
    usb_cdc_poll();
    for (i = 0; i < packet_size && i < 64; ++i) out[i] = packet[i];
    return packet_size;
}
void start(void) { EA = 1; pwm_init(); }
const unsigned char *frame(void) { return ws_grb; }
int animated(void) { return rgb_animated; }
int pending(void) { return rgb_pending; }
void render_next(void) { rgb_idle(); }
void uart_busy(unsigned char busy) { S4CON = busy; }
void receive(unsigned char ch) { S4CON = 1; S4BUF = ch; uart4_isr(); }
int consume(void) {
    if (!request_ready) return 0;
    request_ready = 0;
    return request_length;
}
void render_test(unsigned char count, unsigned char phase, unsigned char pct) {
    RgbSettings rgb = {0,0,0,pct,count,RGB_RAINBOW,0,0};
    ws_render(&rgb, phase);
}
int command(const unsigned char *line, unsigned char size, char *out) {
    return process_request(line, size, out);
}
int elapsed(int i) { return rgb_elapsed[i]; }
int current_tick(void) { return rgb_clock; }
int compare(int index) {
    int widths[4] = {PWMB_CCR5H*256+PWMB_CCR5L, PWMB_CCR6H*256+PWMB_CCR6L,
                     PWMB_CCR7H*256+PWMB_CCR7L, PWMB_CCR8H*256+PWMB_CCR8L};
    return widths[index];
}
"""


class DriveTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(cls.tmp.cleanup)
        folder = Path(cls.tmp.name)
        for name in ("main.c", "servo_protocol.h", "ws2812.h", "usb_cdc.h"):
            (folder / name).write_bytes((PROJECT / name).read_bytes())
        (folder / "STC32G.h").write_text("volatile unsigned char " + ",".join(REGISTERS.split()) + ";")
        (folder / "intrins.h").write_text("#define _nop_() ((void)0)\n")
        (folder / "host.c").write_text(HOST)
        subprocess.run(["cc", "-I.", "-std=c99", "-Wall", "-Wextra", "-Werror", "-shared", "-fPIC",
                        "host.c", PROJECT / "servo_protocol.c", "-o", "drive.so"], cwd=folder, check=True)
        cls.board = ctypes.CDLL(str(folder / "drive.so"))
        cls.board.command.argtypes = [ctypes.c_char_p, ctypes.c_ubyte, ctypes.c_char_p]
        cls.board.frame.restype = ctypes.POINTER(ctypes.c_ubyte)
        cls.board.render_test.argtypes = [ctypes.c_ubyte] * 3
        cls.board.start()

    def send(self, cmd, error=None, **args):
        frame = json.dumps(dict(id=65535, cmd=cmd, **args), separators=(",", ":")).encode()
        out = ctypes.create_string_buffer(256)
        size = self.board.command(frame, len(frame), out)
        self.assertLessEqual(size, 128)
        self.assertEqual(out.raw[size-1:size+1], b"\n\0")
        reply = json.loads(out.raw[:size])
        self.assertEqual(reply["id"], 65535)
        self.assertEqual(reply.get("error"), error, reply)
        self.assertEqual(reply["ok"], error is None)
        return reply

    def test_vibration(self):
        def pins():
            return [ctypes.c_ubyte.in_dll(self.board, f"P2{i}").value for i in range(4)]
        self.send("vibrate", channel=1, ms=200, error="wrong_mode")
        self.send("set", enable_mask=15)
        for conflict in (dict(input_mask=1), dict(rgb_mask=1), dict(spin_mask=1,ch1_us=1500)):
            self.send("ports_set", **{**dict(rgb_mask=0,input_mask=0,vib_mask=1), **conflict}, error="invalid_value")
        for key in ("vib_mask", "input_mask"):
            self.send("ports_set", **{**dict(rgb_mask=0,input_mask=0,vib_mask=0), key:16}, error="invalid_value")
        route=dict(input_mask=0, rgb_mask=0, vib_mask=15)
        self.assertEqual(self.send("ports_set", **route)["enable_mask"],0)
        self.assertEqual(self.send("ports_get")["vib_mask"],15)
        self.assertEqual(ctypes.c_ubyte.in_dll(self.board,"PWMB_ENO").value & 0x55,0)
        self.send("set", enable_mask=1, error="wrong_mode")
        self.send("set", ch4_us=1000, error="wrong_mode")
        for ms in (1,20,41,3020,65535):
            self.send("vibrate", channel=1, ms=ms, error="invalid_value")
        self.send("vibrate", channel=0, ms=40, error="invalid_value")
        self.send("vibrate", channel=1, error="invalid_request")
        for i,ms in enumerate((40,200,3000,500)):
            self.assertEqual(self.send("vibrate", channel=i+1, ms=ms)["ms"],ms)
        self.assertEqual(pins(),[1,1,1,1])
        self.tick(2)
        self.assertEqual(pins(),[0,1,1,1])
        self.send("vibrate",channel=4,ms=0)
        self.tick(8)
        self.assertEqual(pins(),[0,0,1,0])
        self.tick(140)
        self.assertEqual(pins(),[0,0,0,0])
        self.send("vibrate",channel=1,ms=200)
        self.send("ports_set",**route)
        self.assertEqual(pins(),[0,0,0,0])
        self.send("vibrate",channel=1,ms=200)
        self.send("ports_set",input_mask=1,rgb_mask=0)
        self.assertEqual(pins(),[0,0,0,0])

    def widths(self):
        return [self.board.compare(i) for i in range(4)]

    def tick(self, n):
        for _ in range(n):
            self.board.pwmb_isr()

    def setUp(self):
        self.board.uart_busy(0)
        self.send("ports_set", input_mask=0, rgb_mask=0)
        self.send("set", enable_mask=0)

    def pixels(self, count=60):
        frame = self.board.frame()[:3 * count]
        return [(frame[i+1], frame[i], frame[i+2]) for i in range(0, len(frame), 3)]

    def test_rainbow_spatial_gradient_for_every_length(self):
        for count in range(1, 61):
            for phase in range(96):
                self.board.render_test(count, phase, 100)
                for i, pixel in enumerate(self.pixels(count)):
                    hue = (i * 192 // count - 2 * phase) % 192
                    sector, t = divmod(hue, 32)
                    up = (255*t + 16)//32
                    down = 255-up
                    expected = [(255,up,0),(down,255,0),(0,255,up),(0,down,255),(up,0,255),(255,0,down)]
                    self.assertEqual(pixel, expected[sector])
        self.board.render_test(60, 0, 2)
        self.assertTrue(all(max(rgb) == 5 for rgb in self.pixels()))
        self.board.render_test(60, 0, 0)
        self.assertFalse(any(any(pixel) for pixel in self.pixels()))

    def test_colour_motion_and_dark_tail_after_shortening(self):
        self.send("ports_set", rgb_mask=1, input_mask=0)
        self.send("rgb_set", channel=1, brightness=100, effect=1, count=60)
        before = self.pixels()
        self.assertEqual([before[i] for i in (0, 20, 40)], [(255,0,0),(0,255,0),(0,0,255)])
        self.assertEqual(len(set(before)), 60)
        self.tick(32)
        self.board.render_next()
        self.assertEqual(self.pixels(), before[-10:] + before[:-10])
        self.send("rgb_set", channel=1, count=1)
        self.assertEqual(self.pixels()[1:], [(0,0,0)]*59)
        self.send("rgb_set", channel=1, brightness=0)
        self.assertEqual(self.board.animated(), 0)
        self.tick(8)
        self.board.render_next()
        self.assertEqual(self.board.pending(), 0)
        self.assertEqual(self.pixels()[0], (0,0,0))

    def test_no_preset_flash_before_saved_settings_arrive(self):
        self.send("ports_set", rgb_mask=4, input_mask=0)
        self.assertEqual(self.board.animated(), 0)
        self.assertFalse(any(any(p) for p in self.pixels()))
        self.send("rgb_set",channel=3,brightness=0)
        self.tick(50)
        self.board.render_next()
        self.assertFalse(any(any(p) for p in self.pixels()))
        self.send("rgb_set",channel=3,brightness=30)
        self.assertEqual(self.board.animated(),4)
        self.assertEqual(len(set(self.pixels())),60)
        self.assertTrue(all(max(p)==77 for p in self.pixels()))

    def test_usb_split_maximum_timed_reply_and_concurrent_stop(self):
        self.send("ports_set",rgb_mask=4,input_mask=8,spin_mask=3,ch1_us=1490,ch2_us=1510)
        self.send("drive",ms=400,ch1_us=1550,ch2_us=1450)
        fields = dict(channel=3,r=255,g=255,b=255,count=60,brightness=100,effect=3,on_ms=30000,off_ms=30000)
        request = json.dumps(dict(id=65535,cmd="rgb_set",**fields),separators=(",",":")).encode()+b"\n"
        packet = ctypes.create_string_buffer(64)
        def poll(data=b"", busy=False):
            n = self.board.usb_exchange(data,len(data),int(busy),packet)
            self.assertTrue(0 <= n <= 64)
            return packet.raw[:n]
        for i in range(0,len(request),64):
            self.assertEqual(poll(request[i:i+64]),b"")
        first = poll()
        self.assertEqual(len(first),64)
        # The host delays reading the rest while PWM ticks still expire.
        for i in range(26):
            self.assertEqual(poll(busy=True),b"")
            self.tick(1)
            self.board.render_next()
        self.assertEqual(self.widths()[:2],[0,0])
        last = poll()
        self.assertEqual(len(last),63)
        self.assertTrue(last.endswith(b"\n"))
        self.assertEqual(json.loads(first+last),dict(id=65535,ok=True,**fields))
        self.assertEqual(poll(),b"")
        self.assertEqual(self.send("rgb_get", channel=3),dict(id=65535,ok=True,**fields))

    def test_asymmetric_breath_and_blink(self):
        self.send("ports_set",rgb_mask=1,input_mask=0)
        if self.board.current_tick()%2:
            self.tick(1)
        args = dict(channel=1, r=254,g=100,b=40,brightness=50,count=60,on_ms=400,off_ms=1200)
        for fx in (2,3):
            self.send("rgb_set",effect=fx,**args)
            curve = []
            for n in range(81):
                if n:
                    self.tick(1)
                    self.board.render_next()
                self.assertEqual(self.board.elapsed(0), (20*n)%1600)
                self.assertEqual(len(set(self.pixels())),1)
                pixel = self.pixels(1)[0]
                if fx == 3:
                    self.assertEqual(pixel,(127,50,20) if n<20 or n==80 else (0,0,0))
                elif not n%2:
                    curve.append(pixel)
            if fx == 2:
                self.assertEqual(curve[0],(0,0,0))
                self.assertEqual(curve[10],(127,50,20))
                self.assertEqual(curve[-1],(0,0,0))
                self.assertEqual(curve[:11],sorted(curve[:11]))
                self.assertEqual(curve[10:],sorted(curve[10:],reverse=True))
                self.assertEqual(curve[5],curve[25])

    def test_long_independent_cycles_across_tick_wrap_and_uart_retry(self):
        self.send("ports_set",rgb_mask=15,input_mask=0)
        periods=[(100,400),(317,881),(30000,30000),(1957,1088)]
        for i,(on,off) in enumerate(periods):
            self.send("rgb_set",channel=i+1,r=255,brightness=30,effect=2+i%2,on_ms=on,off_ms=off)
        # Irregular servicing must preserve the fractional ms phase, including
        # the longest cycle, even if an incoming UART character delays a frame.
        total=0
        for n in range(430):
            steps=[1,7,4,11,53,188][n%6]
            self.tick(steps)
            total+=20*steps
            self.board.uart_busy(n%7==0)
            for _ in range(4): self.board.render_next()
            for i,pair in enumerate(periods):
                self.assertEqual(self.board.elapsed(i),total%sum(pair))
        self.board.uart_busy(0)
        for _ in range(4): self.board.render_next()
        self.assertEqual(self.board.pending(),0)
        for i in range(4):
            self.send("rgb_set",channel=i+1,brightness=0)
        self.assertEqual(self.board.animated(),0)

    def test_breathe_peak_trough_wrap_and_silent_host_stop(self):
        self.send("ports_set", rgb_mask=4, input_mask=8, spin_mask=3, ch1_us=1490, ch2_us=1510)
        self.send("rgb_set", channel=3, r=250, g=100, b=10, brightness=50, count=60, effect=2)
        self.send("drive", ms=400, ch1_us=1550, ch2_us=1450)
        levels = []
        for n in range(193):
            if n:
                self.tick(1)
                self.board.render_next()
            self.assertEqual(self.widths()[:2], [1550,1450] if n < 20 else [1490,1510] if n < 26 else [0,0])
            if n % 2 == 0:
                pixels = self.pixels()
                self.assertEqual(len(set(pixels)), 1)
                levels.append(pixels[0])
        self.assertEqual(levels[0], (125,50,5))
        self.assertEqual(levels[48], (0,0,0))
        self.assertEqual(levels, levels[::-1])
        self.assertGreater(len(set(levels)), 40)
        self.assertEqual(levels[:49], sorted(levels[:49], reverse=True))
        self.assertEqual(self.send("rgb_get", channel=3)["brightness"], 50)
        self.send("ports_set", rgb_mask=0, input_mask=4)
        self.assertEqual(self.board.animated(), 0)
        self.assertEqual(self.board.pending(), 0)

    def test_unterminated_uart_line_does_not_freeze_light(self):
        self.send("ports_set", rgb_mask=1, input_mask=0)
        self.send("rgb_set", channel=1, brightness=100, effect=1)
        before = self.pixels()
        self.tick(2)
        self.board.receive(ord('{'))
        self.board.render_next()
        self.assertEqual(before, self.pixels())
        self.tick(2)
        self.board.render_next()
        current = self.pixels()
        self.assertNotEqual(before, current)
        self.board.receive(ord('}'))
        self.board.receive(10)
        self.tick(2)
        self.board.render_next()
        self.assertEqual(current, self.pixels())
        self.assertEqual(self.board.consume(), 2)
        self.board.render_next()
        self.assertNotEqual(current, self.pixels())

    def test_each_strip_gets_service_and_retries_after_uart_rx(self):
        self.send("ports_set", rgb_mask=15, input_mask=0)
        for ch in range(1, 5):
            self.send("rgb_set", channel=ch, count=60, effect=2, r=ch*40, brightness=100)
        self.assertEqual(self.board.animated(), 15)
        self.board.uart_busy(1)
        self.tick(2)
        self.board.render_next()
        self.assertEqual(self.board.pending(), 15)
        self.board.uart_busy(0)
        seen = []
        for n in range(4):
            self.board.render_next()
            self.assertEqual(bin(self.board.pending()).count('1'), 3-n)
            seen.append(self.pixels(1)[0][0])
        self.assertEqual(sorted(seen), [40,80,120,160])

    def test_timeout_with_silent_host_and_calibrated_neutrals(self):
        for mask in range(1, 16):
            stops = {f"ch{i+1}_us": 1440 + i*25 for i in range(4) if mask & 1 << i}
            pulses = {key: stop+500 for key, stop in stops.items()}
            self.send("ports_set", spin_mask=mask, rgb_mask=0, input_mask=0, **stops)
            for ms in (100, 399, 400, 3000):
                reply = self.send("drive", ms=ms, **pulses)
                self.assertEqual(reply["drive_mask"], mask)
                self.tick((ms+19)//20-1)
                self.assertEqual(self.widths(), [pulses.get(f"ch{i+1}_us", 0) for i in range(4)])
                self.tick(1)
                self.assertEqual(self.widths(), [stops.get(f"ch{i+1}_us", 0) for i in range(4)])
                self.assertEqual(self.send("get")["drive_mask"], 0)
                self.tick(6)
                self.assertEqual(self.widths(), [0]*4)

    def test_renewal_release_and_no_rearm(self):
        self.send("ports_set", spin_mask=3, ch1_us=1495, ch2_us=1510, rgb_mask=8, input_mask=0)
        self.send("set", enable_mask=4, ch3_us=1800)
        drive = dict(ms=400, ch1_us=1570, ch2_us=1435)
        self.send("drive", **drive)
        self.tick(19)
        self.send("drive", **drive)
        self.tick(15)
        self.send("rgb_set", channel=4, count=60, r=255, brightness=25)
        self.send("set", ch3_us=1670)
        self.tick(4)
        self.assertEqual(self.widths(), [1570, 1435, 1670, 0])
        self.tick(1)
        self.assertEqual(self.widths(), [1495, 1510, 1670, 0])
        self.send("drive", **drive)
        self.assertEqual(self.send("stop")["drive_mask"], 0)
        self.assertEqual(self.widths(), [1495, 1510, 1670, 0])
        self.tick(6)
        self.send("set", enable_mask=4)
        self.assertEqual(self.widths(), [0, 0, 1670, 0])
        self.send("drive", **drive)
        self.send("ports_set", rgb_mask=1, input_mask=2)
        self.tick(200)
        self.assertEqual(self.widths(), [0, 0, 1670, 0])

    def test_handoff_between_wheels_and_independent_servo(self):
        self.send("ports_set", spin_mask=7, ch1_us=1490, ch2_us=1505, ch3_us=1520, rgb_mask=0, input_mask=0)
        wheels = dict(ch1_us=1550, ch2_us=1445, ms=400)
        self.send("drive", **wheels)
        self.assertEqual(self.send("drive", ch3_us=1590, ms=400)["drive_mask"], 4)
        self.assertEqual(self.widths(), [1490, 1505, 1590, 0])
        self.tick(3)
        self.send("drive", ch3_us=1590, ms=400)
        self.tick(3)
        self.assertEqual(self.widths(), [0, 0, 1590, 0])
        self.send("stop")
        self.send("drive", **wheels)
        self.assertEqual(self.widths(), [1550, 1445, 1520, 0])
        self.tick(2)
        self.send("drive", ch3_us=1600, ms=400)
        self.tick(6)
        self.assertEqual(self.widths(), [0, 0, 1600, 0])
        self.send("drive", **wheels)
        self.send("ports_set", spin_mask=0, rgb_mask=0, input_mask=0)
        self.send("set", ch3_us=1730, enable_mask=4)
        self.tick(6)
        self.assertEqual(self.widths(), [0, 0, 1730, 0])

    def test_invalid_writes_are_atomic(self):
        config = dict(spin_mask=3, ch1_us=1490, ch2_us=1500, rgb_mask=4, input_mask=8)
        self.send("ports_set", **config)
        drive = dict(ch1_us=1550, ch2_us=1450, ms=400)
        self.send("drive", **drive)
        self.tick(19)
        for key, value in (("ms",99), ("ms",3001), ("ch1_us",1991), ("ch1_us",989), ("ch2_us",65535)):
            self.send("drive", "invalid_value", **{**drive, key:value})
        for patch in ({"spin_mask":16}, {"ch1_us":1299}, {"ch2_us":1701}, {"input_mask":1}):
            self.send("ports_set", "invalid_value", **{**config, **patch})
        self.send("ports_set", "invalid_request", rgb_mask=0, input_mask=0, spin_mask=1)
        self.send("drive", "invalid_request", ch1_us=1550)
        self.send("drive", "invalid_request", ms=400)
        self.send("drive", "wrong_mode", **drive, ch4_us=1500)
        self.send("stop", "invalid_request", ms=200)
        self.send("get", "invalid_request", ms=600)
        self.send("set", "invalid_request", enable_mask=0, ms=100)
        self.send("set", "wrong_mode", ch2_us=1600)
        self.send("set", "wrong_mode", enable_mask=1)
        self.assertEqual(self.widths(), [1550,1450,0,0])
        self.tick(1)
        self.assertEqual(self.widths(), [1490,1500,0,0])

    def test_all_625_assignments_and_app_identity(self):
        self.assertEqual(self.send("info")["app"], "ONE-G-STC32G12K128")
        for modes in itertools.product(range(5), repeat=4):
            rgb, inputs, spin, vib = [sum(1 << i for i, mode in enumerate(modes) if mode == target)
                                 for target in (1, 2, 3, 4)]
            stops = {f"ch{i+1}_us": 1500 for i, mode in enumerate(modes) if mode == 3}
            self.send("ports_set", rgb_mask=rgb, input_mask=inputs, spin_mask=spin, vib_mask=vib, **stops)
            reply = self.send("ports_get")
            self.assertEqual([reply[k] for k in ("rgb_mask","input_mask","spin_mask")], [rgb,inputs,spin])
            self.assertEqual(reply["vib_mask"],vib)
            self.assertFalse(reply["enable_mask"] & (rgb | inputs | spin | vib))
            state = self.send("get")
            if spin:
                self.assertEqual(state["drive_mask"], 0)
            else:
                self.assertNotIn("drive_mask", state)


if __name__ == "__main__":
    unittest.main()
