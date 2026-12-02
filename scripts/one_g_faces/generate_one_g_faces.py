#!/usr/bin/env python3
"""Build 21 static 240x240 ONE-G GIFs from the saved clean expression atlas.

Uses FFmpeg/FFprobe for one-step image resizing and GIF encoding, like Nezha.
No animation, rotation, API request or intermediate 160px image is used.
"""

import argparse
import html
import json
import os
from pathlib import Path
import shutil
import subprocess
import zipfile

ROOT = Path(__file__).resolve().parents[2]
ART = ROOT / "docs/ONE-G/sucai/ONE-G/generated"
OUTPUT = ROOT / "main/boards/common/one_g_assets/one_g_faces"
SIZE = 240
EMOTIONS = [
    ("neutral", "待机"), ("happy", "开心"), ("laughing", "大笑"),
    ("funny", "搞怪"), ("loving", "喜欢"), ("confident", "自信"),
    ("delicious", "美味"), ("kissy", "亲亲"), ("cool", "酷"),
    ("sad", "难过"), ("crying", "哭泣"), ("angry", "生气"),
    ("surprised", "惊讶"), ("shocked", "震惊"), ("thinking", "思考"),
    ("confused", "疑惑"), ("embarrassed", "害羞"), ("sleepy", "困倦"),
    ("winking", "眨眼"), ("silly", "调皮"), ("relaxed", "放松"),
]


def run(args):
    subprocess.run(args, check=True)


def probe(path):
    data = subprocess.check_output([
        "ffprobe", "-v", "error", "-show_entries", "stream=width,height",
        "-of", "json", str(path),
    ], text=True)
    return json.loads(data)["streams"][0]


def encode(atlas, layout_path, output):
    dimensions = probe(atlas)
    layout = json.loads(layout_path.read_text(encoding="utf-8"))
    if [dimensions["width"], dimensions["height"]] != layout["atlas_size"]:
        raise ValueError("Atlas dimensions do not match layout.json; supply a matching --layout")
    if len(layout["cells"]) != len(EMOTIONS):
        raise ValueError("layout.json must describe all 21 expression cells")
    output.mkdir(parents=True, exist_ok=True)
    manifest = []
    for i, (name, label) in enumerate(EMOTIONS):
        cell = layout["cells"][i]
        if cell["emotion"] != name:
            raise ValueError(f"Unexpected layout emotion: {cell['emotion']}")
        x0, y0, width, height = cell["crop"]
        center_x, center_y = cell["center"]
        canvas = layout["canvas_size"]
        px, py = canvas // 2 - (center_x - x0), canvas // 2 - (center_y - y0)
        if width < SIZE or height < SIZE or px < 0 or py < 0 or px + width > canvas or py + height > canvas:
            raise ValueError(f"Invalid crop/padding for {name}")
        # Flatten near-black source speckles and near-white fill texture BEFORE
        # downsampling. Area resampling has no ringing outside the silhouette;
        # no dithering is applied, retaining smooth grayscale edge coverage.
        tone = "if(lt(val,24),0,if(gt(val,232),255,val))"
        filters = (
            f"crop={width}:{height}:{x0}:{y0},format=rgb24,"
            f"lutrgb=r='{tone}':g='{tone}':b='{tone}',"
            f"pad={canvas}:{canvas}:{px}:{py}:color=black,"
            f"scale={SIZE}:{SIZE}:flags=area,setsar=1,split[colors][frame];"
            "[colors]palettegen=max_colors=256:reserve_transparent=0[palette];"
            "[frame][palette]paletteuse=dither=none"
        )
        target = output / f"one_g_face_{name}.gif"
        run([
            "ffmpeg", "-hide_banner", "-loglevel", "error", "-y",
            "-threads", "1", "-filter_complex_threads", "1", "-i", str(atlas),
            "-filter_complex", filters, "-frames:v", "1", "-loop", "-1", str(target),
        ])
        manifest.append({"emotion": name, "label": label, "file": target.name,
                         "bytes": target.stat().st_size, "width": SIZE,
                         "height": SIZE, "frames": 1, "animated": False})
        print(f"{name:12s} {target.stat().st_size:6d} bytes", flush=True)
    return manifest


def preview(output, preview_dir, manifest):
    preview_dir.mkdir(parents=True, exist_ok=True)
    cards = []
    for item in manifest:
        source = html.escape(Path(os.path.relpath(output / item["file"], preview_dir)).as_posix())
        cards.append(
            f'<article><img width="240" height="240" src="{source}" alt="{item["label"]}">'
            f'<h2>{item["label"]} <small>{item["emotion"]}</small></h2>'
            f'<a download href="{source}">下载 GIF</a></article>'
        )
    page = '''<!doctype html><html lang="zh-CN"><meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>ONE-G 240×240 静态表情包</title><style>
*{box-sizing:border-box}body{margin:0;background:#101113;color:#f2f2f4;font-family:system-ui,sans-serif}
header,main{max-width:1280px;margin:auto;padding:28px}h1{margin:0 0 12px;font-size:32px}
header p{color:#bec1c8;line-height:1.7}main{display:grid;grid-template-columns:repeat(auto-fit,minmax(280px,1fr));gap:18px;padding-top:0}
article{background:#191b20;border:1px solid #30333b;border-radius:18px;padding:18px;text-align:center}
img{display:block;margin:auto;background:black;width:240px;height:240px}h2{font-size:17px;margin:14px 0 12px}
small{font-weight:400;color:#aeb4c2}a{font-size:14px;color:#a6c9ff}
</style><header><h1>ONE-G · 静态表情包</h1>
<p>21 种情绪 · 240 × 240 · 单帧 GIF<br>与 nz 使用相同的静态显示规格。下方按原始像素大小显示。</p>
<a download href="ONE-G表情包.zip">下载全部表情</a></header><main>'''
    page += "\n".join(cards) + "</main></html>"
    (preview_dir / "preview.html").write_text(page, encoding="utf-8")
    (preview_dir / "manifest.json").write_text(json.dumps(manifest, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")


def bundle(output, preview_dir, manifest):
    with zipfile.ZipFile(preview_dir / "ONE-G表情包.zip", "w", zipfile.ZIP_DEFLATED) as archive:
        for item in manifest:
            archive.write(output / item["file"], item["file"])
        archive.writestr("README.txt", "ONE-G 静态表情包\n21 种情绪，240x240 像素，每个 GIF 仅含 1 帧。\n")
    command = ["ffmpeg", "-hide_banner", "-loglevel", "error", "-y", "-filter_complex_threads", "1"]
    for item in manifest:
        command += ["-threads", "1", "-i", str(output / item["file"])]
    layout = "|".join(f"{i % 7 * SIZE}_{i // 7 * SIZE}" for i in range(len(manifest)))
    command += ["-filter_complex", f"xstack=inputs={len(manifest)}:layout={layout}:fill=black",
                "-frames:v", "1", "-threads", "1", str(preview_dir / "overview.png")]
    run(command)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--atlas", type=Path, default=ART / "expression_atlas.png")
    parser.add_argument("--layout", type=Path, default=ART / "layout.json")
    parser.add_argument("--output-dir", type=Path, default=OUTPUT)
    parser.add_argument("--preview-dir", type=Path, default=ART)
    args = parser.parse_args()
    for tool in ("ffmpeg", "ffprobe"):
        if not shutil.which(tool):
            parser.error(f"{tool} is required")
    if not args.atlas.is_file():
        parser.error(f"Missing sprite atlas: {args.atlas}")
    if not args.layout.is_file():
        parser.error(f"Missing crop layout: {args.layout}")
    manifest = encode(args.atlas, args.layout, args.output_dir)
    preview(args.output_dir, args.preview_dir, manifest)
    bundle(args.output_dir, args.preview_dir, manifest)
    print(f"Generated {len(manifest)} static {SIZE}x{SIZE} GIFs, {sum(x['bytes'] for x in manifest):,} bytes total")
    print(f"Preview: {args.preview_dir / 'preview.html'}")


if __name__ == "__main__":
    main()
