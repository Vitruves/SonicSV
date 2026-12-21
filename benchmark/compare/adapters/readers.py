#!/usr/bin/env python3
"""File readers from the Python ecosystem, all columns forced to strings (no type inference).

Usage: readers.py LIBRARY FILE WARMUP ITERS NCOLS NEWLINES(0|1)
Prints one line per timed iteration: <nanoseconds> <rows> <fields>
"""
import sys
import time


def make(lib, path, ncols, newlines):
    if lib == "polars":
        import polars as pl

        def read():
            df = pl.read_csv(path, has_header=False, infer_schema=False)
            return df.height, df.height * df.width
    elif lib == "pyarrow":
        import pyarrow as pa
        import pyarrow.csv as pc
        ro = pc.ReadOptions(autogenerate_column_names=True)
        po = pc.ParseOptions(newlines_in_values=newlines)
        co = pc.ConvertOptions(column_types={"f%d" % i: pa.string() for i in range(ncols)}, strings_can_be_null=False)

        def read():
            t = pc.read_csv(path, read_options=ro, parse_options=po, convert_options=co)
            return t.num_rows, t.num_rows * t.num_columns
    elif lib == "duckdb":
        import duckdb
        # DuckDB's parallel scanner rejects the corpus with line breaks inside quoted
        # fields ("Expected Number of Columns: 4 Found: 1"); it reads it with parallel=false.
        sql = "SELECT * FROM read_csv('%s', header=false, all_varchar=true, delim=',', quote='\"', escape='\"'%s)" % (
            path, ", parallel=false" if newlines else "")

        def read():
            t = duckdb.sql(sql).to_arrow_table()
            return t.num_rows, t.num_rows * t.num_columns
    elif lib == "pandas":
        import pandas as pd

        def read():
            df = pd.read_csv(path, header=None, dtype=str, na_filter=False, engine="c")
            return df.shape[0], df.shape[0] * df.shape[1]
    elif lib == "python_csv":
        import csv

        def read():
            rows = fields = 0
            with open(path, newline="", encoding="utf-8") as f:
                for row in csv.reader(f):
                    rows += 1
                    fields += len(row)
            return rows, fields
    else:
        sys.exit("unknown library: " + lib)
    return read


def main():
    lib, path = sys.argv[1], sys.argv[2]
    warmup, iters, ncols, newlines = int(sys.argv[3]), int(sys.argv[4]), int(sys.argv[5]), sys.argv[6] == "1"
    read = make(lib, path, ncols, newlines)
    for i in range(warmup + iters):
        t0 = time.perf_counter_ns()
        rows, fields = read()
        ns = time.perf_counter_ns() - t0
        if i >= warmup:
            print(ns, rows, fields, flush=True)


if __name__ == "__main__":
    main()
