#!/usr/bin/env bash
set -euo pipefail

if (( $# != 2 )); then
    echo "用法：bash build_windows_exe.sh <Windows 工具 ZIP> <EXE 输出目录>" >&2
    exit 2
fi

tool_dir="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
unzip -tq "$1"
work="$(mktemp -d)"
trap 'rm -rf -- "$work"' EXIT
cp "$1" "$work/portable.zip"
cp "$tool_dir"/{batch_flash_windows.go,standalone_windows.go} "$work/"
(
    cd "$work"
    GOOS=windows GOARCH=amd64 CGO_ENABLED=0 GOTOOLCHAIN=local GOCACHE="$work/go-cache" \
        go build -trimpath -ldflags='-H windowsgui -s -w' \
        -o ONE-G-USB-Batch.exe batch_flash_windows.go standalone_windows.go
)
mkdir -p -- "$2"
mv -- "$work/ONE-G-USB-Batch.exe" "$2/"
printf '%s\n' "$2/ONE-G-USB-Batch.exe"
