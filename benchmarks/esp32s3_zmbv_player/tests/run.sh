#!/usr/bin/env bash
# Host check of the badge's ZMBV decoder against the source frames.
#   benchmarks/esp32s3_zmbv_player/tests/run.sh CLIP.rv565...
# Packs each clip with pack_zmbv.py, builds tests/host_test.c with the
# bundled tinfl and checks every frame and every changed-block flag.
set -eo pipefail
[ $# -gt 0 ] || { echo "usage: $0 CLIP.rv565..." >&2; exit 2; }
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../../.." && pwd)
out=$(mktemp -d)
trap 'rm -rf "$out"' EXIT
cc -std=c99 -O2 -Wall -Wextra -Werror -DZMBV_BUNDLED_TINFL=1 \
    -I"$here/../main" -I"$root/src" \
    "$here/host_test.c" "$here/../main/zmbv_dec.c" "$root/src/third_party/miniz_tinfl.c" \
    -o "$out/host_test"
for clip in "$@"; do
    name=$(basename "$clip" .rv565)
    python3 "$here/../pack_zmbv.py" "$clip" "$out/$name.zpk" --frames "$out/$name.raw"
    "$out/host_test" "$out/$name.zpk" "$out/$name.raw"
done
