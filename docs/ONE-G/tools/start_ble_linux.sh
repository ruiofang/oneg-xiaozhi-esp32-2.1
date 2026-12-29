#!/usr/bin/env bash
set -euo pipefail
base="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
if [[ -f "$base/ONE-G-BLE" ]]; then
    if [[ ! -x "$base/ONE-G-BLE" ]]; then
        echo '请在解压后的目录执行 chmod +x ONE-G-BLE' >&2
        exit 1
    fi
    exec "$base/ONE-G-BLE" "$@"
fi
exec python3 "$base/ubuntu_ble/ubuntu_ble.py" "$@"
