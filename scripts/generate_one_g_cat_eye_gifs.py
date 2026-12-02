#!/usr/bin/env python3
"""Export the V2.1 LVGL vector expressions as 160×160 looping GIFs."""

import argparse
import subprocess
from pathlib import Path
from tempfile import TemporaryDirectory

from PIL import Image


ROOT = Path(__file__).resolve().parents[1]
SIZE = 160
FRAME_BYTES = SIZE * SIZE * 3
FRAME_MS = 50
DEFAULT_OUTPUT = ROOT / "main/boards/common/one_g_assets/cat_eye_gifs"


def encode(raw_path, output):
    raw = raw_path.read_bytes()
    if not raw or len(raw) % FRAME_BYTES:
        raise ValueError(f"Invalid captured frames: {raw_path}")
    frames = [
        Image.frombytes("RGB", (SIZE, SIZE), raw[i:i + FRAME_BYTES], "raw", "BGR")
        for i in range(0, len(raw), FRAME_BYTES)
    ]
    # Keep one palette per GIF so changes between frames do not shift colors.
    samples = frames[::4]
    strip = Image.new("RGB", (SIZE, SIZE * len(samples)))
    for i, frame in enumerate(samples):
        strip.paste(frame, (0, SIZE * i))
    palette = strip.quantize(colors=64)
    indexed = [frame.quantize(palette=palette, dither=Image.Dither.NONE) for frame in frames]
    indexed[0].save(output, save_all=True, append_images=indexed[1:],
                    duration=FRAME_MS, loop=0, disposal=1, optimize=False)
    with Image.open(output) as gif:
        if gif.n_frames < 2 or gif.info.get("loop") != 0:
            raise ValueError(f"Expected a looping animation: {output}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, default=DEFAULT_OUTPUT)
    parser.add_argument("--build-dir", type=Path, default=ROOT / "build/cat-eye-export-host")
    args = parser.parse_args()
    subprocess.run(["cmake", "-S", str(ROOT / "scripts/one_g_cat_eye_export"),
                    "-B", str(args.build_dir), "-DCMAKE_BUILD_TYPE=Release"], check=True)
    subprocess.run(["cmake", "--build", str(args.build_dir), "--parallel", "8"], check=True)
    renderer = args.build_dir.resolve() / "render_cat_eyes"
    for layout in ("single", "dual"):
        destination = args.output / layout
        destination.mkdir(parents=True, exist_ok=True)
        with TemporaryDirectory() as work:
            subprocess.run([str(renderer), work, layout], check=True)
            sources = sorted(Path(work).glob("*.bgr"))
            for raw_path in sources:
                encode(raw_path, destination / f"cat_eye_{raw_path.stem}.gif")
        print(f"{layout}: {len(sources)} GIFs in {destination}")


if __name__ == "__main__":
    main()
