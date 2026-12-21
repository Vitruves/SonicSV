#!/bin/sh
# Fetch the competitor parsers at pinned versions and build every adapter with
# the same optimisation level. Everything lands under build/bench (gitignored).
# Requires: cc, c++, cargo, go, curl, make.
set -eu

HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
OUT="$ROOT/build/bench"
TP="$OUT/third_party"
BIN="$OUT/bin"
CC=${CC:-cc}
CXX=${CXX:-c++}
OPT="-O3 -march=native -DNDEBUG"
mkdir -p "$TP" "$BIN"

ZSV_VERSION=1.4.4
CSV_PARSER_VERSION=5.10.2
LIBCSV_REF=b1d5212831842ee5869d99bc208a21837e4037d5

fetch_tar() { # url dir
    if [ ! -d "$2" ]; then
        mkdir -p "$2"
        curl -fsSL "$1" | tar xz -C "$2" --strip-components=1
    fi
}

fetch_tar "https://github.com/liquidaty/zsv/archive/refs/tags/v$ZSV_VERSION.tar.gz" "$TP/zsv"
fetch_tar "https://github.com/rgamble/libcsv/archive/$LIBCSV_REF.tar.gz" "$TP/libcsv"
if [ ! -f "$TP/csv-parser/csv.hpp" ]; then
    mkdir -p "$TP/csv-parser"
    curl -fsSL -o "$TP/csv-parser/csv.hpp" "https://github.com/vincentlaucsb/csv-parser/releases/download/v$CSV_PARSER_VERSION/csv.hpp"
fi

# zsv: upstream build system, upstream release flags (-O3 -march=native).
ZSV_LIB=$(find "$TP/zsv/build" -name libzsv.a 2>/dev/null | head -1)
if [ -z "$ZSV_LIB" ]; then
    (cd "$TP/zsv" && ./configure --prefix="$TP/zsv/_install" >/dev/null && make -C src build >/dev/null)
    ZSV_LIB=$(find "$TP/zsv/build" -name libzsv.a | head -1)
fi

POSIX="-D_POSIX_C_SOURCE=200809L -D_DEFAULT_SOURCE -D_DARWIN_C_SOURCE"
A="$HERE/adapters"
$CC -std=c11 $OPT $POSIX -I"$ROOT" -I"$A" -o "$BIN/sonicsv" "$A/sonicsv.c" -lpthread -lm
$CC -std=c11 $OPT $POSIX -I"$ROOT" -I"$A" -o "$BIN/sonicsv_columnar" "$A/columnar.c" -lpthread -lm
$CC -std=c11 $OPT -I"$TP/libcsv" -I"$A" -o "$BIN/libcsv" "$A/libcsv.c" "$TP/libcsv/libcsv.c"
$CC -std=gnu11 $OPT -I"$TP/zsv/include" -I"$A" -o "$BIN/zsv" "$A/zsv.c" "$ZSV_LIB" -lpthread -lm
$CXX -std=c++17 $OPT -I"$TP/csv-parser" -I"$A" -o "$BIN/csv_parser" "$A/csvparser.cpp" -lpthread
(cd "$A/rust" && RUSTFLAGS="-C target-cpu=native" cargo build --release --quiet --target-dir "$OUT/rust")
cp "$OUT/rust/release/rust_csv" "$OUT/rust/release/rust_simd_csv" "$BIN/"
(cd "$A/go" && go build -o "$BIN/go_csv" .)
ls -1 "$BIN"
