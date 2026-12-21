#!/usr/bin/env python3
"""Run the comparison and write one CSV row per (parser, corpus, round).

Design: every round runs every (corpus, parser) pair once, in a fresh process and
in shuffled order, so slow drift (thermal throttling, background load) lands on all
parsers alike and each round is a matched block for the paired tests in analyze.py.
A process does one untimed warm-up parse, then several timed ones; its sample is
the fastest timed parse, the estimate least disturbed by other load on the machine.

Tiers:
  native   tokenizers, one thread, data in memory (adapters/*.c, rust, go)
  readers  file on disk to string columns in memory (adapters/columnar.c, readers.py)
  scaling  SonicSV as a column reader with 1 to 8 threads (parallel_unordered)

--max-load L makes every round wait until the 1-minute load average is below L
(for at most --max-wait seconds over the whole run), so that a busy machine does
not end up in the numbers; the load seen by each round is kept in the .meta.json.

Usage: run.py native|readers|scaling DATA_DIR BIN_DIR OUT_CSV [--rounds N] [--python PATH]
              [--max-load L] [--max-wait SECONDS]
"""
import argparse
import csv
import json
import os
import random
import subprocess
import sys
import time

NATIVE = {
    "SonicSV": ["sonicsv"],
    "simd-csv (Rust)": ["rust_simd_csv"],
    "zsv": ["zsv"],
    "csv (Rust)": ["rust_csv"],
    "csv-parser (C++)": ["csv_parser"],
    "encoding/csv (Go)": ["go_csv"],
    "libcsv": ["libcsv"],
}
READERS = ["polars", "pyarrow", "duckdb", "pandas", "python_csv"]
READER_CORPORA = ["numeric", "mixed", "text"]
WARMUP = 1
ITERS = {"native": 5, "readers": 3, "scaling": 5}
SCALING_THREADS = [1, 2, 3, 4, 6, 8]


def sample(cmd):
    out = subprocess.run(cmd, check=True, capture_output=True, text=True).stdout.split("\n")
    lines = [l.split() for l in out if l.strip()]
    ns = min(int(l[0]) for l in lines)
    tallies = {tuple(l[1:]) for l in lines}
    assert len(tallies) == 1, (cmd, tallies)
    return ns, tallies.pop()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("tier", choices=["native", "readers", "scaling"])
    ap.add_argument("data_dir")
    ap.add_argument("bin_dir")
    ap.add_argument("out_csv")
    ap.add_argument("--rounds", type=int, default=30)
    ap.add_argument("--python", default=sys.executable)
    ap.add_argument("--max-load", type=float, default=0.0)
    ap.add_argument("--max-wait", type=float, default=600.0)
    args = ap.parse_args()

    iters = str(ITERS[args.tier])
    corpora = json.load(open(os.path.join(args.data_dir, "manifest.json")))
    here = os.path.dirname(os.path.abspath(__file__))
    jobs = []
    for c in corpora:
        if args.tier == "native":
            for name, (binary,) in NATIVE.items():
                jobs.append((c, name, [os.path.join(args.bin_dir, binary), c["path"], str(WARMUP), iters]))
        elif c["name"] in READER_CORPORA:
            col = os.path.join(args.bin_dir, "sonicsv_columnar")
            if args.tier == "scaling":
                for t in SCALING_THREADS:
                    jobs.append((c, str(t), [col, c["path"], str(WARMUP), iters] + (["unordered", str(t)] if t > 1 else [])))
                continue
            jobs.append((c, "SonicSV (1 thread)", [col, c["path"], str(WARMUP), iters]))
            jobs.append((c, "SonicSV (all cores)", [col, c["path"], str(WARMUP), iters, "unordered"]))
            for lib in READERS:
                jobs.append((c, lib, [args.python, "-I", os.path.join(here, "adapters", "readers.py"), lib, c["path"], str(WARMUP), iters, str(c["ncols"]), "1" if c["newlines"] else "0"]))

    expected = {}
    t_start = time.time()
    load = {"start": os.getloadavg(), "per_round": [], "waited_seconds": 0}
    with open(args.out_csv, "w", newline="") as f:
        w = csv.writer(f)
        w.writerow(["tier", "corpus", "parser", "round", "position", "ns", "file_bytes", "rows", "fields"])
        for rnd in range(args.rounds):
            while args.max_load and os.getloadavg()[0] > args.max_load and load["waited_seconds"] < args.max_wait:
                time.sleep(5)
                load["waited_seconds"] += 5
            load["per_round"].append(round(os.getloadavg()[0], 2))
            order = jobs[:]
            random.Random(1000 + rnd).shuffle(order)
            for pos, (c, name, cmd) in enumerate(order):
                ns, tally = sample(cmd)
                # Equal work check: natives must agree on rows, fields, decoded bytes and checksum; readers on rows and fields.
                key = tally if args.tier == "native" else tally[:2]
                ref = expected.setdefault(c["name"], key)
                if key != ref:
                    sys.exit("TALLY MISMATCH on %s: %s gave %s, expected %s" % (c["name"], name, key, ref))
                w.writerow([args.tier, c["name"], name, rnd, pos, int(ns), c["bytes"], tally[0], tally[1]])
                f.flush()
            print("round %d/%d done, %.0f s elapsed, load %.1f" % (rnd + 1, args.rounds, time.time() - t_start, load["per_round"][-1]), flush=True)
    load["end"] = os.getloadavg()
    meta = {"tier": args.tier, "rounds": args.rounds, "warmup": WARMUP, "timed_parses": ITERS[args.tier], "statistic": "fastest timed parse per process",
            "load_average": load, "seconds": round(time.time() - t_start), "corpora": [{k: c[k] for k in ("name", "bytes", "rows", "ncols", "description")} for c in corpora]}
    json.dump(meta, open(os.path.splitext(args.out_csv)[0] + ".meta.json", "w"), indent=1)


if __name__ == "__main__":
    main()
