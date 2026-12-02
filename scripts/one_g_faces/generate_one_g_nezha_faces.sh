#!/usr/bin/env bash
set -euo pipefail

project_dir=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
source_dir=${1:-"${project_dir}/docs/ONE-G/sucai/nz"}
output_dir=${2:-"${project_dir}/main/boards/common/one_g_assets/nezha_faces"}

emotions=(
    angry confident confused cool crying delicious embarrassed funny happy
    kissy laughing loving neutral relaxed sad shocked silly sleepy surprised
    thinking winking
)

mkdir -p "${output_dir}"

for emotion in "${emotions[@]}"; do
    source_emotion=${emotion}
    # 原素材没有单独的中性图，relaxed 最接近待机中性表情。
    if [[ "${emotion}" == "neutral" ]]; then
        source_emotion=relaxed
    fi

    input_file="${source_dir}/${source_emotion}.gif"
    output_file="${output_dir}/nezha_face_${emotion}.gif"
    if [[ ! -f "${input_file}" ]]; then
        echo "Missing source: ${input_file}" >&2
        exit 1
    fi

    ffmpeg -hide_banner -loglevel error -y -i "${input_file}" \
        -filter_complex "color=c=black:s=240x240[bg];[0:v]scale=240:240:force_original_aspect_ratio=decrease:flags=lanczos[fg];[bg][fg]overlay=(W-w)/2:(H-h)/2:format=auto,format=rgb24" \
        -frames:v 1 "${output_file}"
done

echo "Generated ${#emotions[@]} Nezha GIFs in ${output_dir}"
