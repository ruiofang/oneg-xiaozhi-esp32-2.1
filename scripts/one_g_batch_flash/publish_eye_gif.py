"""Package a staged ONE-G GIF release, then archive older versions in DIY_TOOL."""
import argparse
import hashlib
import io
import mmap
import os
from pathlib import Path
import re
import shutil
import tarfile
import tempfile
import zipfile

DEFAULT_ROOT = Path(__file__).resolve().parents[3] / "DIY_TOOL"
VERSION = re.compile(r"ONE-G-GIF-v(\d+)\.(\d+)\.(\d+)")
# Archive prefix, directory in the release, launcher, editor path, format.
PACKAGES = (
    ("Windows-x64", "Windows-x64/ONE-G-GIF", "ONE-G-GIF.exe", "app/eye_gif_studio.html", "zip"),
    ("Linux-x86_64", "Linux-x86_64/ONE-G-GIF", "ONE-G-GIF", "_internal/eye_gif_studio.html", "gztar"),
    ("USB", "ONE-G-GIF-USB", "eye_gif_usb.py", "eye_gif_studio.html", "zip"),
)


def version(folder):
    match = VERSION.fullmatch(folder.name)
    if match and not folder.is_symlink() and folder.is_dir():
        return tuple(map(int, match.groups()))
    return None


def digest(path):
    sha = hashlib.sha256()
    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b""):
            sha.update(chunk)
    return sha.hexdigest()


def embedded_editor(start):
    """Validate the actual Qt editor shipped inside a standalone executable."""
    if start.suffix == ".exe":
        # Go embeds the portable ZIP before the PE trailer, outside ZipFile's
        # usual end-of-file search window.
        with start.open("rb") as inp, mmap.mmap(inp.fileno(), 0, access=mmap.ACCESS_READ) as data:
            end = data.rfind(b"PK\x05\x06")
            if end < 0:
                raise ValueError("未找到内置 Windows 编辑器")
            with zipfile.ZipFile(io.BytesIO(data[:end+22])) as z:
                return z.read("ONE-G-GIF/app/eye_gif_studio.html")
    from PyInstaller.archive.readers import CArchiveReader
    return CArchiveReader(str(start)).extract("eye_gif_studio.html")


def package(release):
    tag = release.name.removeprefix("ONE-G-GIF-")
    html = (release / "ONE-G-GIF-USB/eye_gif_studio.html").read_bytes()
    page = html.decode("utf-8")
    date = re.search(r'<time datetime="(\d{4}-\d{2}-\d{2})"', page)
    if not date or f" {tag}</title>" not in page:
        raise ValueError("编辑器版本或日期与发布目录不匹配")
    packages = {}
    for platform, relative, launcher, editor, fmt in PACKAGES:
        folder = release / relative
        start = folder / launcher
        if not start.is_file() or not start.stat().st_size:
            raise ValueError(f"{platform} 启动文件缺失")
        standalone = platform != "USB" and not (folder / editor).exists()
        page_data = embedded_editor(start) if standalone else (folder / editor).read_bytes()
        if page_data != html:
            raise ValueError(f"{platform} 启动文件缺失或编辑器不一致")
        suffix = ".zip" if fmt == "zip" else ".tar.gz"
        name = f"ONE-G-GIF-{platform}-{tag}-{date[1]}{suffix}"
        packages[name] = (folder, launcher if standalone else editor, fmt, suffix)

    archives = release / "压缩包"
    if archives.is_symlink():
        raise ValueError("压缩包目录不能是符号链接")
    if not archives.exists():
        with tempfile.TemporaryDirectory(dir=release) as tmp:
            output = Path(tmp) / "压缩包"
            output.mkdir()
            for name, (folder, _, fmt, suffix) in packages.items():
                shutil.make_archive(str(output / name.removesuffix(suffix)), fmt,
                                    root_dir=folder.parent, base_dir=folder.name)
            (output / "SHA256SUMS.txt").write_text("".join(
                f"{digest(output / name)}  {name}\n" for name in sorted(packages)), encoding="utf-8")
            output.rename(archives)

    # Reuse previously built packages without rewriting or re-dating them.
    sums = (archives / "SHA256SUMS.txt").read_text(encoding="utf-8").splitlines()
    if len(sums) != len(packages):
        raise ValueError("压缩包校验清单不完整")
    for name, (folder, editor, fmt, _) in packages.items():
        path = archives / name
        if path.is_symlink() or f"{digest(path)}  {name}" not in sums:
            raise ValueError(f"{name} 校验失败")
        member = f"{folder.name}/{editor}"
        if fmt == "zip":
            with zipfile.ZipFile(path) as archive:
                embedded = archive.read(member)
        else:
            with tarfile.open(path, "r:gz") as archive:
                embedded = archive.extractfile(member).read()
        if editor.endswith(".html"):
            valid = embedded == html
        else:
            valid = hashlib.sha256(embedded).hexdigest() == digest(folder / editor)
        if not valid:
            raise ValueError(f"{name} 内的编辑器与发布目录不一致")


def publish(root, release=None):
    root = root.resolve()
    if release is not None:
        root.mkdir(parents=True, exist_ok=True)
    installed = {path: v for path in root.iterdir() if (v := version(path)) is not None}
    if release is None:
        if not installed:
            raise ValueError("找不到 ONE-G-GIF-v主版.次版.修订版 目录")
        release = max(installed, key=installed.get)
    current = version(release)
    if current is None or any(v > current for v in installed.values()):
        raise ValueError("目录名称不符合要求或已有更高版本")
    release = release.resolve()
    target = root / release.name
    history = root / "历史备份"
    if history.is_symlink() or (history.exists() and not history.is_dir()):
        raise ValueError("历史备份必须为本地目录")
    if release != target and os.path.lexists(target):
        raise FileExistsError(f"{target} 已存在，保留原版")

    package(release)
    if release != target:
        release.rename(target)
    print(f"新版校验通过  {target}")
    for old, number in installed.items():
        if number >= current:
            continue
        history.mkdir(exist_ok=True)
        destination = history / old.name
        index = 1
        while os.path.lexists(destination):
            index += 1
            destination = history / f"{old.name}-{index}"
        old.rename(destination)
        print(f"已归档  {destination}")
    return target


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description="发布猫眼 GIF 工具，校验新版后自动归档旧版")
    parser.add_argument("release", nargs="?", type=Path, help="同一磁盘的新版目录，默认取 DIY_TOOL 中的最高版本")
    parser.add_argument("--root", type=Path, default=DEFAULT_ROOT, help="交付目录，默认使用工程旁的 DIY_TOOL")
    args = parser.parse_args()
    try:
        publish(args.root, args.release)
    except (OSError, ValueError, KeyError, tarfile.TarError, zipfile.BadZipFile) as error:
        parser.exit(1, f"发布未完成，已保留现有文件。{error}\n")
