#!/bin/sh
exec "${STC_PYTHON:-/usr/bin/python3}" "$(dirname -- "$0")/stc.py" flash-cdc "$@"
