#!/usr/bin/env python3
"""Apply a version-pinned ONE-G startup fix without editing managed_components."""
import argparse
import hashlib
from pathlib import Path

UPSTREAM_SHA256 = "d083f58107b30f257d7a6b6c0f8cefac8d02911fcf60c10a50caad1ef91bf0bb"
FUNCTIONS = (
    "AtUart::~AtUart()",
    "bool AtUart::DetectBaudRate()",
    "bool AtUart::SetBaudRate(int new_baud_rate)",
    "void AtUart::ReceiveTask()",
)


def function_text(source, signature):
    marker = signature + " {"
    if source.count(marker) != 1:
        raise ValueError("Expected exactly one " + signature)
    start = source.index(marker)
    end = source.index("\n}", start) + 2
    return source[start:end]


def patch_source(source, recovery):
    if hashlib.sha256(source.encode()).hexdigest() != UPSTREAM_SHA256:
        raise ValueError("esp-ml307 at_uart.cc changed; review the ONE-G recovery patch before upgrading")
    for signature in FUNCTIONS:
        source = source.replace(function_text(source, signature),
                                function_text(recovery, signature), 1)
    preamble = recovery[:recovery.index("AtUart::~AtUart()")]
    return source.replace('#define TAG "AtUart"', '#define TAG "AtUart"\n\n' + preamble, 1)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--source", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    recovery = Path(__file__).with_name("at_uart_recovery.inc").read_text()
    patched = patch_source(args.source.read_text(), recovery)
    args.output.parent.mkdir(parents=True, exist_ok=True)
    if not args.output.exists() or args.output.read_text() != patched:
        args.output.write_text(patched)


if __name__ == "__main__":
    main()
