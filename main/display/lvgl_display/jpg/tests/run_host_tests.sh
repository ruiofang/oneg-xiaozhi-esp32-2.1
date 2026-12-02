#!/usr/bin/env bash
set -euo pipefail
test_dir="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
repo_dir="$(cd -- "$test_dir/../../../../.." && pwd)"
codec_include="$repo_dir/managed_components/espressif__esp_new_jpeg/include"
if [[ ! -f "$codec_include/esp_jpeg_enc.h" ]]; then
    echo "Missing real esp_new_jpeg headers: $codec_include" >&2
    exit 1
fi
build_dir="$(mktemp -d "${TMPDIR:-/tmp}/one-g-jpeg-host.XXXXXX")"
trap 'rm -rf -- "$build_dir"' EXIT
flags=(-std=c++17 -g -O1 -Wall -Wextra -Wno-unused-function -I"$test_dir/stubs" -I"$codec_include" -I"$test_dir/..")
if [[ "${SANITIZE:-1}" == 1 ]]; then
    flags+=(-fsanitize=address,undefined -fno-omit-frame-pointer -fno-pie -no-pie)
fi
"${CXX:-g++}" "${flags[@]}" -include "$test_dir/stubs/intercept_alloc.h" -c "$test_dir/../image_to_jpeg.cpp" -o "$build_dir/image_to_jpeg.o"
"${CXX:-g++}" "${flags[@]}" "$test_dir/image_to_jpeg_host_test.cpp" "$build_dir/image_to_jpeg.o" -o "$build_dir/jpeg_host_test"
ASAN_OPTIONS="${ASAN_OPTIONS:-detect_leaks=1}" "$build_dir/jpeg_host_test"
