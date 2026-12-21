#!/usr/bin/env python3
"""Generate the benchmark corpora. Deterministic: same seed, same bytes.

Each corpus is built from a pool of unique random rows, sampled with replacement
until the target size is reached. Every corpus is RFC 4180 (LF row ends, "" escapes)
and has a fixed column count, so every parser sees the same rows and fields.

Usage: gen_data.py OUT_DIR [SIZE_MB]
"""
import json
import os
import random
import string
import sys

POOL_ROWS = 50_000
ALNUM = string.ascii_letters + string.digits
WORDS = ("the quick brown fox jumps over lazy dog parser vector column stream buffer value "
         "record field quote comma line header table index memory cache branch lane byte "
         "signal report update status review order client region market quarter total").split()


def q(s):
    return '"' + s.replace('"', '""') + '"'


def maybe_q(s):
    return q(s) if any(c in s for c in ',"\n') else s


def word_text(rng, lo, hi, comma=0.0, quote=0.0, newline=0.0):
    out, size = [], 0
    target = rng.randint(lo, hi)
    while size < target:
        w = rng.choice(WORDS)
        r = rng.random()
        if r < comma:
            w += ","
        elif r < comma + quote:
            w = '"' + w + '"'
        elif r < comma + quote + newline:
            w += "\n"
        out.append(w)
        size += len(w) + 1
    return " ".join(out)


def token(rng, lo, hi):
    return "".join(rng.choices(ALNUM, k=rng.randint(lo, hi)))


def row_numeric(rng):
    cols = [str(rng.randint(1, 99_999_999)), str(1_700_000_000 + rng.randint(0, 40_000_000))]
    cols += ["%.*f" % (rng.randint(1, 6), rng.uniform(-1000, 1000)) for _ in range(6)]
    cols += [str(rng.randint(0, 255)), str(rng.randint(0, 1))]
    return cols


def row_mixed(rng):
    first, last = rng.choice(WORDS).title(), rng.choice(WORDS).title()
    note = word_text(rng, 10, 60, comma=0.08, quote=0.02) if rng.random() < 0.6 else ""
    return [str(rng.randint(1, 9_999_999)), token(rng, 32, 32).lower(), first, last,
            "%s.%s@example.org" % (first.lower(), last.lower()),
            "20%02d-%02d-%02d" % (rng.randint(10, 26), rng.randint(1, 12), rng.randint(1, 28)),
            rng.choice(["FR", "DE", "US", "JP", "BR", "IN", "GB", "CA"]), rng.choice(WORDS).title(),
            "%.2f" % rng.uniform(0, 50_000), rng.choice(["active", "pending", "closed", "error"]),
            rng.choice(["true", "false"]), maybe_q(note)]


def row_wide(rng):
    return [("" if rng.random() < 0.15 else token(rng, 1, 7)) for _ in range(60)]


def row_text(rng):
    body = word_text(rng, 80, 600, comma=0.10, quote=0.03, newline=0.02)
    return [str(rng.randint(1, 9_999_999)), "2026-%02d-%02dT%02d:%02d:%02dZ" % (rng.randint(1, 12), rng.randint(1, 28), rng.randint(0, 23), rng.randint(0, 59), rng.randint(0, 59)),
            rng.choice(WORDS) + str(rng.randint(1, 999)), maybe_q(body)]


def row_quoted(rng):
    cols = [str(rng.randint(1, 9_999_999)), token(rng, 5, 12), word_text(rng, 5, 25, quote=0.05), "%.2f" % rng.uniform(0, 9999),
            token(rng, 8, 8), word_text(rng, 5, 25, comma=0.15), rng.choice(["yes", "no"]), token(rng, 10, 24)]
    return [q(c) for c in cols]


def row_long(rng):
    return [token(rng, 64, 64), "https://example.org/" + token(rng, 40, 160), token(rng, 80, 240), token(rng, 100, 200), token(rng, 60, 180), str(rng.randint(1, 10**12))]


CORPORA = [
    ("numeric", row_numeric, 10, False, "10 numeric columns, ~6 bytes per field"),
    ("mixed", row_mixed, 12, False, "12 columns: names, dates, quoted notes"),
    ("wide", row_wide, 60, False, "60 very short columns, 15% empty"),
    ("quoted", row_quoted, 8, False, "8 columns, every field quoted"),
    ("text", row_text, 4, True, "long quoted text with line breaks"),
    ("long", row_long, 6, False, "6 unquoted columns of 60 to 240 bytes"),
]


def main():
    out_dir = sys.argv[1]
    size = int(float(sys.argv[2]) * 1_000_000) if len(sys.argv) > 2 else 100_000_000
    os.makedirs(out_dir, exist_ok=True)
    manifest = []
    for seed, (name, make, ncols, newlines, desc) in enumerate(CORPORA, start=1):
        rng = random.Random(seed)
        pool = []
        for _ in range(POOL_ROWS):
            cols = make(rng)
            assert len(cols) == ncols
            pool.append(",".join(cols) + "\n")
        path = os.path.join(out_dir, name + ".csv")
        written = rows = 0
        with open(path, "w", newline="", encoding="ascii") as f:
            while written < size:
                batch = rng.choices(pool, k=4096)
                chunk = "".join(batch)
                f.write(chunk)
                written += len(chunk)
                rows += len(batch)
        manifest.append({"name": name, "path": os.path.abspath(path), "bytes": written, "rows": rows, "ncols": ncols, "newlines": newlines, "description": desc})
        print("%-8s %6.1f MB  %9d rows  %2d cols" % (name, written / 1e6, rows, ncols))
    with open(os.path.join(out_dir, "manifest.json"), "w") as f:
        json.dump(manifest, f, indent=1)


if __name__ == "__main__":
    main()
