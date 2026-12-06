#!/usr/bin/env bash
set -euo pipefail

if (( $# != 2 )); then
    echo "用法：bash build_windows.sh <ESP-IDF 编译目录> <输出目录>" >&2
    exit 2
fi

tool_dir="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
build_dir="$(cd -- "$1" && pwd)"
mkdir -p -- "$2"
output_dir="$(cd -- "$2" && pwd)"
work="$(mktemp -d)"
trap 'rm -rf -- "$work"' EXIT

name="ONE-G-USB-Batch"
package="$work/$name"
runtime="$package/runtime"
site_packages="$runtime/Lib/site-packages"
mkdir -p "$package/build/bootloader" "$package/build/partition_table" "$site_packages" "$work/tcl" "$work/wheels"
cp "$tool_dir"/{batch_flash.py,flash_core.py} "$package/"
cp "$tool_dir/windows_readme.txt" "$package/使用说明.txt"
cp "$tool_dir/../../LICENSE" "$package/LICENSE.txt"
cp "$build_dir"/{xiaozhi.bin,ota_data_initial.bin,generated_assets.bin} "$package/build/"
cp "$build_dir/bootloader/bootloader.bin" "$package/build/bootloader/"
cp "$build_dir/partition_table/partition-table.bin" "$package/build/partition_table/"
if [[ -f "$build_dir/flasher_args.json" ]]; then
    cp "$build_dir/flasher_args.json" "$package/build/"
fi
bash "$tool_dir/start.sh" --check --firmware "$package/build"

python_version="3.13.17"
python_url="https://www.python.org/ftp/python/$python_version"
curl -fsSL --retry 2 "$python_url/python-$python_version-embed-amd64.zip" -o "$work/python.zip"
curl -fsSL --retry 2 "$python_url/amd64/tcltk.msi" -o "$work/tcltk.msi"
(
    cd "$work"
    sha256sum -c <<'EOF'
9e35319bffedab8b36ad44d8f377cb4f1733bcec257a0b6d04d94f01486ddb38  python.zip
ae3e5f9dd998b36d14655cd3444d0af906c1849c60aee40994eeb1e460a3cabf  tcltk.msi
EOF
)
unzip -q "$work/python.zip" -d "$runtime"
msiextract -C "$work/tcl" "$work/tcltk.msi" >/dev/null
cp "$work/tcl/DLLs"/{_tkinter.pyd,tcl86t.dll,tk86t.dll,zlib1.dll} "$runtime/"
mkdir -p "$runtime/tcl"
cp -R "$work/tcl/Lib/tkinter" "$runtime/Lib/"
cp -R "$work/tcl/tcl"/{tcl8,tcl8.6,tk8.6} "$runtime/tcl/"
rm -rf "$runtime/tcl/tk8.6/demos"
cat >"$runtime/python313._pth" <<'EOF'
python313.zip
.
Lib
Lib/site-packages
..
EOF

pip=(python3 -m pip --isolated --disable-pip-version-check --no-cache-dir)
index=(--index-url https://pypi.org/simple)
mkdir -p "$package/source"
"${pip[@]}" download "${index[@]}" --no-deps --no-binary=:all: --dest "$package/source" esptool==4.11.0
(
    cd "$package/source"
    sha256sum -c <<'EOF'
496571e4f6e36f7dc9a730dd485c4a9d522c9e7d6bb90ea2fec0a049275fbfad  esptool-4.11.0.tar.gz
EOF
)
"${pip[@]}" wheel "${index[@]}" --no-deps --wheel-dir "$work/wheels" "$package/source/esptool-4.11.0.tar.gz"
"${pip[@]}" install "${index[@]}" --find-links "$work/wheels" --only-binary=:all: --no-deps --no-compile \
    --platform win_amd64 --python-version 3.13 --implementation cp --abi cp313 --target "$site_packages" \
    -r "$tool_dir/windows_requirements.txt"
# These Python entry points and scripts are generated for the Linux packaging host.
rm -rf "$site_packages/bin"

GOOS=windows GOARCH=amd64 CGO_ENABLED=0 GOTOOLCHAIN=local GOCACHE="$work/go-cache" \
    go build -trimpath -ldflags='-H windowsgui -s -w' -o "$package/$name.exe" "$tool_dir/batch_flash_windows.go"
cp "$(go env GOROOT)/LICENSE" "$runtime/GO-LICENSE.txt"
(
    cd "$work"
    zip -qr "$name-windows-x64.zip" "$name"
    unzip -tq "$name-windows-x64.zip"
)
mv -- "$work/$name-windows-x64.zip" "$output_dir/"
printf '%s\n' "$output_dir/$name-windows-x64.zip"
