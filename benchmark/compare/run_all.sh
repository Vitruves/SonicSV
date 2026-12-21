#!/bin/sh
# Whole comparison, end to end: build the adapters, generate the corpora, run
# both tiers, then compute the statistics and redraw the README charts.
# Takes about half an hour. Requires cc, c++, cargo, go, curl, make and uv.
# Usage: run_all.sh [CORPUS_MB] [NATIVE_ROUNDS] [READER_ROUNDS]
set -eu

HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
OUT="$ROOT/build/bench"
RESULTS="$ROOT/benchmark/results"
PY="$OUT/venv/bin/python"
SIZE=${1:-64}
NATIVE_ROUNDS=${2:-30}
READER_ROUNDS=${3:-16}

"$HERE/build.sh"
[ -x "$PY" ] || uv venv -q --python 3.13 "$OUT/venv"
uv pip install -q --python "$PY" -r "$HERE/requirements.txt"
mkdir -p "$RESULTS"
"$PY" -I "$HERE/gen_data.py" "$OUT/data" "$SIZE"
# Each round waits for a quiet machine (1-minute load average), within a time budget.
"$PY" -I "$HERE/run.py" native "$OUT/data" "$OUT/bin" "$RESULTS/native.csv" --rounds "$NATIVE_ROUNDS" --max-load 4
"$PY" -I "$HERE/run.py" readers "$OUT/data" "$OUT/bin" "$RESULTS/readers.csv" --rounds "$READER_ROUNDS" --python "$PY" --max-load 3.5 --max-wait 1200
"$PY" -I "$HERE/run.py" scaling "$OUT/data" "$OUT/bin" "$RESULTS/scaling.csv" --rounds 10 --max-load 3.5
"$PY" -I "$HERE/analyze.py" "$RESULTS" "$ROOT/img"
