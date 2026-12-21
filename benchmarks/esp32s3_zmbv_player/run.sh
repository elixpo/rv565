#!/usr/bin/env bash
# Build, flash and measure one ZMBV clip on the Falera Badge.
#   benchmarks/esp32s3_zmbv_player/run.sh CLIP.zpk [OVERLAP=1] [MODE=0] [PORT=/dev/ttyACM0] [PASSES=4]
# MODE 0 sends whole frames, 1 each changed block, 2 runs of changed blocks.
# Writes measurements/<clip>-<overlap|serial>-<frames|blocks|runs>.log next
# to this script and prints the pass lines. Needs ESP-IDF 5.5 (IDF_PATH, or ~/esp/esp-idf-v5.5.1).
set -eo pipefail
[ -f "${1:-}" ] || { echo "usage: $0 CLIP.zpk [OVERLAP=1] [MODE=0] [PORT] [PASSES]" >&2; exit 2; }
clip=$(realpath "$1")
overlap=${2:-1}
mode=${3:-0}
port=${4:-/dev/ttyACM0}
passes=${5:-4}
here=$(cd "$(dirname "$0")" && pwd)
modes=(frames blocks runs)
name=$(basename "$clip" .zpk)-$([ "$overlap" = 1 ] && echo overlap || echo serial)-${modes[$mode]}
build="$here/build/$name"

if ! command -v idf.py >/dev/null 2>&1; then
    export IDF_PATH=${IDF_PATH:-$HOME/esp/esp-idf-v5.5.1}
    # Use the ESP-IDF Python 3.11 environment even when another python3 is first on PATH.
    for env in "$HOME"/.espressif/python_env/idf5.5_py3.1[0-3]_env; do
        [ -x "$env/bin/python" ] && export IDF_PYTHON_ENV_PATH="$env"
    done
    . "$IDF_PATH/export.sh" >/dev/null || { echo "ESP-IDF export failed" >&2; exit 1; }
fi

cd "$here"
log="$build.log"
mkdir -p "$(dirname "$log")"
echo "== $name: building"
idf.py -B "$build" -DZMBV_CLIP="$clip" -DZMBV_OVERLAP="$overlap" -DZMBV_MODE="$mode" build >"$log" 2>&1 \
    || { tail -30 "$log"; echo "build failed, full log: $log" >&2; exit 1; }
echo "== $name: flashing $port"
idf.py -B "$build" -p "$port" flash >>"$log" 2>&1 \
    || { tail -30 "$log"; echo "flash failed, full log: $log" >&2; exit 1; }
echo "== $name: measuring"
mkdir -p measurements
python - "$port" "$passes" "measurements/$name.log" <<'PY'
import sys, time
import serial
port, passes, out = sys.argv[1], int(sys.argv[2]), sys.argv[3]
lines, seen = [], 0
with serial.Serial(port, 115200, timeout=1) as s:
    s.dtr = False; s.rts = True; time.sleep(0.1); s.rts = False  # reset into the app
    deadline = time.time() + 30 + 15 * passes
    while seen < passes and time.time() < deadline:
        line = s.readline().decode(errors="replace").rstrip()
        if not line:
            continue
        if line.startswith(("clip ", "pass ")) or "zmbv:" in line:
            print(line, flush=True)
            lines.append(line)
            seen += line.startswith("pass ")
open(out, "w").write("\n".join(lines) + "\n")
if seen < passes:
    sys.exit("only %d of %d passes seen; see %s" % (seen, passes, out))
PY
