"""Build the four-channel servo firmware with the SDCC MCS-251 port."""

import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile


PROJECT = Path(__file__).resolve().parents[1]
LOCAL_SDCC = PROJECT / "build" / "sdcc-c251" / "bin" / "sdcc"
DEMO = PROJECT / "native" / "stc_cdc_demo"
PORT = ["-mmcs251", "--model-large", "--std-c17"]
SFRS = """
    P0 P1 P2 P3 P0M0 P0M1 P1M0 P1M1 P2M0 P2M1 P3M0 P3M1 IE IE2
    P_SW2 S4BUF S4CON T4T3M T4H T4L WDT_CONTR IAP_CONTR WTST CKCON
    USBCLK USBCON USBADR USBDAT AUXR TMOD TCON TH0 TL0
""".split()
BIT_NAMES = {"EA": ("IE", 7), "P03": ("P0", 3), "P11": ("P1", 1), "P33": ("P3", 3),
             "P20": ("P2", 0), "P21": ("P2", 1), "P22": ("P2", 2), "P23": ("P2", 3)}


def register_header():
    vendor = (PROJECT / "STC32G.h").read_text(encoding="gb18030")
    registers = dict(re.findall(r"^sfr\s+(\w+)\s*=\s*(0x[\da-f]+)\s*;", vendor, re.I | re.M))
    lines = ["#pragma once", "#define UART4_VECTOR 18", "#define PWMB_VECTOR 27"]
    lines.extend(f"__sfr __at({registers[name]}) {name};" for name in SFRS)
    for bit, (register, offset) in BIT_NAMES.items():
        lines.append(f"__sbit __at({int(registers[register], 16) + offset:#x}) {bit};")
    for xfr, address in re.findall(
        r"^#define\s+(\w+)\s+\(\*\(unsigned char volatile far \*\)(0x[\da-f]+)\)",
        vendor, re.I | re.M,
    ):
        if xfr.startswith("PWMB_") or xfr in ("CLKDIV", "IRC48MCR", "P0PU", "P1PU", "P2IE"):
            lines.append(f"#define {xfr} (*(volatile __xdata unsigned char *){address}UL)")
    usb_registers = vendor[vendor.index("#define     USBBASE"):vendor.index("#define     INT0_VECTOR")]
    lines.extend(line for line in usb_registers.splitlines() if line.startswith("#define"))
    return "\n".join(lines) + "\n"


def replace_once(source, old, new):
    if source.count(old) != 1:
        raise ValueError(f"STC CDC demo changed, expected one occurrence of {old!r}")
    return source.replace(old, new, 1)


def stage_sources(stage):
    for name in ("main.c", "servo_protocol.c", "servo_protocol.h", "usb_cdc.h", "ws2812.h"):
        shutil.copyfile(PROJECT / name, stage / name)
    shutil.copyfile(PROJECT / "native" / "cdc.c", stage / "cdc.c")
    (stage / "stc251.h").write_text(register_header(), encoding="ascii")
    (stage / "stc.h").write_text(
        '#pragma once\n#include "stc251.h"\n#include "config.h"\n'
        'typedef unsigned char BYTE;\ntypedef unsigned char BOOL;\n'
        'typedef unsigned short WORD;\ntypedef unsigned long DWORD;\n'
        '#define xdata __xdata\n#define code __code\n',
        encoding="ascii",
    )
    sources = ("usb.c", "usb_req_std.c", "usb_req_class.c", "usb_req_vendor.c", "usb_desc.c", "util.c")
    headers = ("config.h", "usb.h", "usb_req_std.h", "usb_req_class.h",
               "usb_req_vendor.h", "usb_desc.h", "util.h")
    for name in (*sources, *headers):
        source = (DEMO / name).read_text(encoding="gb18030")
        if name in ("usb.c", "usb.h"):
            source = re.sub(
                r"\b(BYTE|BOOL)(\s+(?:DeviceState|UsbInBusy|UsbOutBusy|RxRptr|RxWptr|TxRptr|TxWptr);)",
                r"volatile \1\2", source,
            )
        if name == "usb.c":
            source = replace_once(source, "EUSB = 1;", "IE2 |= 0x80u;")
            source = replace_once(source, "usb_isr() interrupt 25", "usb_isr(void) __interrupt(25)")
            source = replace_once(source, "if (RxWptr - RxRptr >=", "if ((BYTE)(RxWptr - RxRptr) >=")
            source = replace_once(
                source, "void usb_reset()\n{",
                "void usb_reset()\n{\n    RxRptr = RxWptr = 0;\n    UsbInBusy = UsbOutBusy = 0;",
            )
            source = replace_once(
                source, "usb_read_fifo(FIFO0, (BYTE *)&Setup);",
                "if (usb_read_reg(COUNT0) != 8u) {\n"
                "                usb_setup_stall();\n                return;\n            }\n"
                "            usb_read_fifo(FIFO0, (BYTE *)&Setup);",
            )
            source = replace_once(
                source, "cnt = usb_read_fifo(FIFO0, Ep0State.pData);",
                "if (usb_read_reg(COUNT0) > Ep0State.wSize) {\n"
                "        usb_setup_stall();\n        return;\n    }\n"
                "    cnt = usb_read_fifo(FIFO0, Ep0State.pData);",
            )
        if name == "usb_req_class.c":
            source = replace_once(source, '#include "uart.h"\n', "")
            source = replace_once(
                source, "LINECODING LineCoding;",
                "LINECODING LineCoding = {0x00c20100UL, 0, 0, 8};",
            )
            source = replace_once(
                source, "void usb_set_line_coding()\n{\n    if ((DeviceState != DEVSTATE_CONFIGURED) ||",
                "void usb_set_line_coding()\n{\n    if (Setup.wLength != 7u || "
                "(DeviceState != DEVSTATE_CONFIGURED) ||",
            )
            source = replace_once(
                source, "Ep0State.wSize = Setup.wLength;\n\n    usb_setup_in();",
                "Ep0State.wSize = (Setup.wLength < 7u) ? Setup.wLength : 7u;\n\n    usb_setup_in();",
            )
            source = source[:source.index("void usb_uart_settings()")] + "void usb_uart_settings(void) {}\n"
        source = re.sub(r"^(void (?:usb_\w+))\(\)", r"\1(void)", source, flags=re.M)
        if name in ("usb_desc.c", "usb_desc.h"):
            source = re.sub(r"\bchar code ", "const char code ", source)
        (stage / name).write_text(source, encoding="utf-8")
    return ("main.c", "servo_protocol.c", "cdc.c", *sources)


def build(compiler, destination, validate):
    executable = shutil.which(os.fspath(compiler))
    if executable is None:
        raise ValueError("找不到 sdcc，请通过 --sdcc 指定启用了 mcs251 的编译器")
    executable = str(Path(executable).resolve())
    probe = subprocess.run(
        [executable, "-mmcs251", "--version"], capture_output=True, text=True,
    )
    if probe.returncode or not re.search(r"\bmcs251\b", probe.stdout, re.I):
        raise ValueError("此 SDCC 缺少 mcs251 后端，需要 sdcc-c251 分支")
    destination.parent.mkdir(parents=True, exist_ok=True)
    log_path = destination.with_suffix(".log")
    with tempfile.TemporaryDirectory(prefix="servo-sdcc-") as work:
        stage = Path(work)
        sources = stage_sources(stage)
        output = stage / "servo_pwm.ihx"
        objects = [Path(source).with_suffix(".rel").name for source in sources]
        with log_path.open("w", encoding="utf-8") as log:
            log.write(probe.stdout)
            log.flush()
            try:
                for source in sources:
                    subprocess.run([executable, *PORT, "-c", source], cwd=stage,
                                   check=True, stdout=log, stderr=subprocess.STDOUT)
                subprocess.run(
                    [executable, *PORT, "--code-loc", "0xff0000", "--xram-loc", "0x10000",
                     "--out-fmt-ihx", "-o", output.name, *objects],
                    cwd=stage, check=True, stdout=log, stderr=subprocess.STDOUT,
                )
            except subprocess.CalledProcessError as exc:
                raise ValueError(f"SDCC 编译或链接失败，详见 {log_path}") from exc
        length = len(validate(output))
        shutil.copyfile(output, destination)
        shutil.copyfile(output.with_suffix(".map"), destination.with_suffix(".map"))
        print(f"已生成 {destination}，程序区 {length} 字节")
