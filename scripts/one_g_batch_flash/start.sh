#!/usr/bin/env bash
set -euo pipefail

tool_dir="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
app=batch_flash.py
imports='import esptool, serial, tkinter; assert esptool.__version__ == "4.11.0"'
if [[ "${1:-}" == "--expressions" ]]; then
    shift
    app=eye_gif_usb.py
    imports='import esptool, serial; assert esptool.__version__ == "4.11.0"'
fi
for python in "$tool_dir/.venv/bin/python" "${IDF_PYTHON_ENV_PATH:-/nonexistent}/bin/python" \
    python3 "$HOME"/.espressif/python_env/idf*/bin/python; do
    if "$python" -c "$imports" 2>/dev/null; then
        exec "$python" "$tool_dir/$app" "$@"
    fi
done

cat >&2 <<EOF
没有找到 esptool 4.11.0、pyserial 和 Tkinter。
在工具目录运行以下命令安装环境，再执行 ./start.sh
    python3 -m venv .venv
    .venv/bin/python -m pip install -r requirements.txt
Ubuntu 如缺少 Tkinter 或 venv，可安装系统包 python3-tk 和 python3-venv。
EOF
exit 1
