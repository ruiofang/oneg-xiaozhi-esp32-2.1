#!/usr/bin/env bash
# Usage: bash build_ubuntu.sh output-directory [one_g_control.html]
set -euo pipefail
src="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
dest="${1:?Provide an output directory}"
page="${2:-$src/../../../../main/boards/one-g-s3cam-4g-v2.1/one_g_control.html}"
mkdir -p "$dest"
work="$(mktemp -d)"
trap 'rm -rf -- "$work"' EXIT
cp "$page" "$work/ONE-G-手机遥控.html"
export PYINSTALLER_CONFIG_DIR="$work/cache"
python3 -m PyInstaller --noconfirm --onefile --clean --noupx \
  --workpath "$work/build" --specpath "$work" --distpath "$work/dist" \
  --name ONE-G-BLE --add-data "$src/ubuntu.js:." --add-data "$work/ONE-G-手机遥控.html:." \
  --exclude-module PyQt5 --exclude-module tkinter --exclude-module gi --exclude-module numpy \
  --exclude-module IPython --exclude-module matplotlib --exclude-module pytest \
  --exclude-module cryptography --exclude-module requests --exclude-module PIL \
  "$src/ubuntu_ble.py"
"$work/dist/ONE-G-BLE" --check | grep -F "$(sha256sum "$page" | cut -c1-64)"
install -m 755 "$work/dist/ONE-G-BLE" "$dest/ONE-G-BLE"

