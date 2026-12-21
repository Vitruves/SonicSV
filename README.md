<h1 align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="img/sonicsv-dark.png">
    <img src="img/sonicsv-light.png" alt="SonicSV: fast CSV parser in pure C" width="400">
  </picture>
</h1>

<p align="center">
  <b>A single-header CSV parser for C that reads gigabytes per second.</b><br>
  SIMD on x86-64 and ARM64, streaming callbacks, optional multithreading, no dependencies.
</p>

<p align="center">
  <a href="https://github.com/Vitruves/SonicSV/actions/workflows/ci.yml"><img src="https://img.shields.io/github/actions/workflow/status/Vitruves/SonicSV/ci.yml?branch=main&style=flat-square&label=CI&labelColor=0d2b45" alt="CI status"></a>
  <a href="https://github.com/Vitruves/SonicSV"><img src="https://img.shields.io/badge/version-4.0.0-2196f3?style=flat-square&labelColor=0d2b45" alt="Version 4.0.0"></a>
  <a href="sonicsv.h"><img src="https://img.shields.io/badge/license-MIT-4caf50?style=flat-square&labelColor=0d2b45" alt="MIT license"></a>
  <a href="#platforms"><img src="https://img.shields.io/badge/C-99%20%C2%B7%2011%20%C2%B7%2017-2196f3?style=flat-square&labelColor=0d2b45" alt="C99, C11, C17"></a>
  <a href="#using-from-c"><img src="https://img.shields.io/badge/C%2B%2B-11%20to%2020-2196f3?style=flat-square&labelColor=0d2b45" alt="C++11 to C++20"></a>
  <a href="#installation"><img src="https://img.shields.io/badge/single%20header-no%20dependencies-4caf50?style=flat-square&labelColor=0d2b45" alt="Single header, no dependencies"></a>
</p>

<p align="center">
  <a href="#platforms"><img src="https://img.shields.io/badge/x86--64-SSE4.2%20%C2%B7%20AVX2%20%C2%B7%20AVX--512-4caf50?style=flat-square&labelColor=0d2b45" alt="x86-64: SSE4.2, AVX2, AVX-512"></a>
  <a href="#platforms"><img src="https://img.shields.io/badge/ARM64-NEON-4caf50?style=flat-square&labelColor=0d2b45" alt="ARM64: NEON"></a>
  <a href="#platforms"><img src="https://img.shields.io/badge/elsewhere-scalar%20fallback-4caf50?style=flat-square&labelColor=0d2b45" alt="Scalar fallback elsewhere"></a>
  <a href="#platforms"><img src="https://img.shields.io/badge/runs%20on-Linux%20%C2%B7%20macOS%20%C2%B7%20Windows-2196f3?style=flat-square&labelColor=0d2b45" alt="Linux, macOS, Windows"></a>
  <a href="#testing"><img src="https://img.shields.io/badge/tested-differential%20fuzzing%20%C2%B7%20sanitizers-2196f3?style=flat-square&labelColor=0d2b45" alt="Differential fuzzing and sanitizers"></a>
</p>

<p align="center">
  <a href="#installation">Installation</a> &nbsp;·&nbsp;
  <a href="#quick-start">Quick start</a> &nbsp;·&nbsp;
  <a href="#multithreading">Multithreading</a> &nbsp;·&nbsp;
  <a href="#performance">Performance</a> &nbsp;·&nbsp;
  <a href="#api">API</a> &nbsp;·&nbsp;
  <a href="#advanced-usage">Advanced usage</a> &nbsp;·&nbsp;
  <a href="#reproducing-the-benchmarks">Reproduce the benchmarks</a>
</p>

<br>

<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="img/bench-overview-dark.svg">
    <img src="img/bench-overview-light.svg" alt="Bar chart of parsing throughput, one thread, geometric mean over six corpora: SonicSV 4.32 GB/s, simd-csv (Rust) 2.19 GB/s, csv (Rust) 1.00 GB/s, encoding/csv (Go) 0.86 GB/s, zsv 0.71 GB/s, csv-parser (C++) 0.60 GB/s, libcsv 0.29 GB/s." width="880">
  </picture>
</p>

On an Apple M3, one thread of SonicSV parses **4.32 GB/s** (geometric mean over six kinds of CSV): **1.97×** the next fastest parser tested, simd-csv (Rust), and **14.9×** libcsv. It is the fastest of the seven on every corpus, from 1.99 GB/s on the densest one to 14.1 GB/s on long fields. With all cores and the opt-in [`parallel_unordered`](#multithreading) mode, it turns a file into string columns at **6.12 GB/s**, 1.77× polars. [How this was measured](#performance).


<br>

## Features

- **One file.** Drop `sonicsv.h` into your project and define `SONICSV_IMPLEMENTATION` in one translation unit. C99 and later; also compiles as C++11 to C++20.
- **SIMD chosen at run time.** SSE4.2, AVX2 and AVX-512 on x86-64, NEON on ARM64, a tuned scalar path everywhere else. The same binary runs on all of them.
- **Streaming callbacks.** Rows reach your function as they are parsed, and fields point straight into the input whenever they can. Files larger than memory are fine.
- **Real-world CSV.** Quoted fields, `""` escapes, line breaks inside quotes, LF, CRLF and CR row ends, UTF-8 BOM, any delimiter and quote character, optional strict mode.
- **Multithreading for large inputs**, opt-in, with results identical to the sequential parse: in input order with `enable_parallel`, or with your callback spread over every core with `parallel_unordered`. [Which one to use](#multithreading).
- **Bounded.** Limits on field size, row size and memory protect against hostile input.
- **Tested.** 83 unit tests, a differential fuzzer that checks every entry point against a reference parser, a C/C++ compatibility matrix, ASan and UBSan in CI.


<br>

## Installation

SonicSV is one header with no dependencies: there is nothing to build or link. Copy `sonicsv.h` next to your sources:

```bash
curl -O https://raw.githubusercontent.com/Vitruves/SonicSV/main/sonicsv.h
```

Or install it system-wide:

```bash
git clone https://github.com/Vitruves/SonicSV.git && cd SonicSV
make install              # /usr/local/include
make install PREFIX=...   # custom prefix
```

Build targets: `make test`, `make test-compat`, `make fuzz`, `make example`, `make benchmark`, `make bench-compare`, `make clean`.


<br>

## Quick Start

```c
#define SONICSV_IMPLEMENTATION
#include "sonicsv.h"

void on_row(const csv_row_t *row, void *ctx) {
    for (size_t i = 0; i < row->num_fields; i++) {
        const csv_field_t *f = csv_get_field(row, i);
        printf("%.*s ", (int)f->size, f->data);
    }
    printf("\n");
}

int main(void) {
    csv_parser_t *p = csv_parser_create(NULL);
    csv_parser_set_row_callback(p, on_row, NULL);
    csv_parse_file(p, "data.csv");
    csv_parser_destroy(p);
}
```

Compile:

```bash
# GCC / Clang / MinGW
gcc -O3 -march=native your_program.c -o your_program

# MSVC (native Windows)
cl /std:c11 /O2 your_program.c
```

### Preprocessor defines

**`SONICSV_IMPLEMENTATION`** — required, set in code.

In **exactly one** `.c` file, `#define` it before the include to emit the implementation. Other TUs just `#include "sonicsv.h"` normally. Defining it in more than one TU produces linker errors (`multiple definition of csv_parser_create`, …).

```c
#define SONICSV_IMPLEMENTATION
#include "sonicsv.h"
```

CPU SIMD is auto-detected at runtime (per-function `__attribute__((target(...)))` on GCC/Clang; scalar fallback on MSVC). `-march=native` is fine for local builds; for portable binaries just use `-O3` — the dispatcher still picks AVX-512 / AVX2 / SSE4.2 / NEON when the host CPU supports them.

<details>
<summary><b><code>SONICSV_HAVE_STDATOMIC</code> — optional, MSVC only</b></summary>

By default on MSVC, sonicsv uses a bundled `_Interlocked*`-intrinsics shim, so it builds out of the box on any MSVC version. Define this on the command line to use real `<stdatomic.h>` instead — requires MSVC 17.8+ with `/std:c11 /experimental:c11atomics`. GCC, Clang, MinGW, and clang-cl always use `<stdatomic.h>`; this flag is a no-op for them.

```bash
cl /std:c11 /experimental:c11atomics /DSONICSV_HAVE_STDATOMIC /O2 your_program.c
```

</details>

<details>
<summary><b>Other build switches</b></summary>

| Define | Effect |
| --- | --- |
| `SONICSV_DISABLE_SIMD` | Compile the scalar path only |
| `SONICSV_DISABLE_AVX512` | Leave AVX-512 out (old toolchains) |
| `SONICSV_NO_PARALLEL` | Compile the multithreaded path out |
| `SONICSV_NO_MMAP` | Never memory-map files |
| `SONICSV_STATIC` | Give every function internal linkage |

</details>

<details>
<summary><b id="using-from-c">Using from C++</b></summary>

The public API is `extern "C"`, so you can call it directly from C++. Put the implementation in a single `.c` TU and let your `.cpp` files include only the public header:

```c
// sonicsv_impl.c — compile as C
#define SONICSV_IMPLEMENTATION
#include "sonicsv.h"
```

```cpp
// app.cpp — compile as C++, link against sonicsv_impl.o
#include "sonicsv.h"
// ... call csv_parser_create, csv_parse_file, etc.
```

The implementation also compiles directly as C++11, C++17 and C++20 (`make test-compat` checks all three), so defining `SONICSV_IMPLEMENTATION` in one `.cpp` file works too.

</details>


<br>

## Multithreading

**SonicSV parses on one thread unless you ask otherwise.** There are two multithreaded modes. Both are opt-in, and they differ in one thing that decides how much you gain: the thread your row callback runs on.

| | Default | `enable_parallel` | `enable_parallel` + `parallel_unordered` |
| --- | --- | --- | --- |
| Parsing runs on | the calling thread | worker threads | worker threads |
| Row callback runs on | the calling thread | the calling thread, one row at a time | the worker threads, concurrently |
| Order of the callbacks | input order | input order | input order inside a chunk (about 1 MiB), chunks in any order |
| Callback must be thread-safe | no | no | **yes** |
| Rows, fields, `row_number`, `byte_offset`, errors, statistics | reference | identical | identical |
| Speedup measured on a column-building callback, 8 threads | 1× | 1.2 to 1.8× | **2.9 to 3.7×** |

> [!IMPORTANT]
> `parallel_unordered` is **off by default**, and setting `enable_parallel` does not turn it on. `enable_parallel` alone is the safe mode: an existing callback keeps working unchanged, but every callback still runs on the calling thread, so the gain is small as soon as the callback does real work. `parallel_unordered` is the fast mode: it runs the callback on every core, and in exchange your callback must be thread-safe. **Every multi-core figure in [Performance](#performance) uses `parallel_unordered`.**

Which one to pick:

- **Your callback writes to shared state without locks, or relies on rows arriving in order** (printing, appending to one array, a running total): use `enable_parallel` alone, or stay sequential. Nothing else to change.
- **Your callback can keep its state per thread** (per-worker buffers, counters, columns that you merge at the end): add `parallel_unordered` and index that state with `row->worker`. This is what the benchmarks do.

The speedups in the table are for a callback that copies every field into string columns, on an Apple M3 with 4 performance and 4 efficiency cores: the `parallel_unordered` figures are the [scaling measurements](#scaling-with-threads) below, the `enable_parallel` ones a best-of-20 run of the same job on the same machine.

### In input order: `enable_parallel`

```c
csv_parse_options_t opts = csv_default_options();
opts.enable_parallel = true;
opts.num_threads     = 0;            // <= 1 (the default is 1): one worker per online CPU
csv_parser_t *p = csv_parser_create(&opts);
csv_parser_set_row_callback(p, on_row, ctx);
csv_parse_file(p, "big.csv");        // or csv_parse_buffer(p, buf, len, true)
```

- **When it applies:** `csv_parse_file`, `csv_parse_string` and `csv_parse_buffer(..., is_final = true)` with at least 4 MiB of input, on a parser at a row boundary (fresh, or after complete rows were streamed). Smaller inputs and streaming calls (`is_final = false`, `csv_parse_stream`) are parsed sequentially. This holds for both modes.
- **Same results:** rows, fields, `quoted` flags, `row_number`, `byte_offset`, errors (code, message, row number) and statistics totals are identical to the sequential parse.
- **Same callback contract:** the row callback runs on the calling thread, one row at a time, in input order, so it doesn't need to be thread-safe. Field pointers are valid during the callback only, as always.
- **How it works:** worker threads cut the input at row boundaries (found from quote parity), parse the chunks with private parsers and hand the rows back in order; the calling thread runs the callbacks. If a cut turns out not to be a row boundary (a literal `"` inside an unquoted field can mislead the quote parity) or a chunk hits an error, the rows before it are delivered and the rest of the input is parsed sequentially, so results stay exact.
- **Throughput:** the workers parse, but the callbacks run one at a time on the calling thread, so the work your callback does per row bounds the speedup. When that work is the larger part (converting values, building columns), this mode gains little: use `parallel_unordered`.
- **Memory:** up to 3 parsed chunks per worker (about 1 MiB of input each) are buffered. `max_memory_kb` doesn't count this memory.

### On the worker threads: `parallel_unordered`

```c
typedef struct { uint64_t rows, bytes; char pad[48]; } tally_t;   // one cache line per worker

static void on_row(const csv_row_t *row, void *ctx) {
    tally_t *t = &((tally_t *)ctx)[row->worker];                   // this worker's slot: no lock
    t->rows++;
    for (size_t i = 0; i < row->num_fields; i++) t->bytes += row->fields[i].size;
}

tally_t tally[SONICSV_PARALLEL_MAX_THREADS] = {0};
csv_parse_options_t opts = csv_default_options();
opts.enable_parallel    = true;
opts.parallel_unordered = true;      // off by default: the callback below is thread-safe
csv_parser_t *p = csv_parser_create(&opts);
csv_parser_set_row_callback(p, on_row, tally);
csv_parse_file(p, "big.csv");
// sum tally[0 .. SONICSV_PARALLEL_MAX_THREADS-1] here
```

- **What changes:** the row callback runs on the worker threads. The rows of a chunk (about 1 MiB of input) arrive in order on one thread; chunks arrive concurrently and in any order. Your callback must be thread-safe.
- **What doesn't:** the rows, fields, `row_number`, `byte_offset`, errors and statistics are still exactly those of the sequential parse. Use `row_number` or `byte_offset` to restore the input order if you need it.
- **`row->worker`** is the index of the calling worker: below `num_threads` when you set it, below `SONICSV_PARALLEL_MAX_THREADS` (64) otherwise. Index per-thread state with it instead of locking. Rows that the workers could not take (the sequential fallback described above) are delivered on the calling thread, as worker 0, once every worker has returned.
- **It needs `enable_parallel`:** set alone, `parallel_unordered` does nothing.
- **Memory:** one parsed chunk per worker.

Both modes use pthreads on POSIX systems and native threads on Windows. Where threads are unavailable (WASI, Emscripten) or with `SONICSV_NO_PARALLEL`, the options are accepted and the input is parsed sequentially.


<br>

## Performance

Everything below was measured on one machine: an Apple M3 MacBook Air (4 performance and 4 efficiency cores, 16 GB), macOS 27.2, Apple clang 21. Every parser was built from source at its release settings (`-O3 -march=native`, or Rust `--release` with fat LTO and `target-cpu=native`). Numbers are GB/s, where 1 GB is 10⁹ bytes.

### One thread, data in memory

The same job for every parser: the file is already in memory, and for every row the benchmark visits every decoded field, adds up its length and reads its first byte. A run only counts if all parsers report the same rows, fields, decoded bytes and checksum, so nobody wins by doing less.

<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="img/bench-corpora-dark.svg">
    <img src="img/bench-corpora-light.svg" alt="Six small bar charts, one per corpus, of throughput in GB/s for the seven parsers. SonicSV: numeric 3.72, mixed 3.52, wide 1.99, quoted 3.76, text 4.70, long 14.1." width="880">
  </picture>
</p>

SonicSV leads on all six. The closest call is `mixed`, 1.37× ahead of simd-csv (Rust); the widest gap is `long`, 45.7× ahead of libcsv. Short fields are the hard case for any SIMD parser, since there is a delimiter to act on every few bytes: `wide` and `numeric` are where every parser is slowest.

<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="img/bench-speedup-dark.svg">
    <img src="img/bench-speedup-light.svg" alt="Dot plot on a log axis of how many times faster SonicSV is than each parser, geometric mean with 95% confidence interval: simd-csv (Rust) 1.97×, csv (Rust) 4.30×, encoding/csv (Go) 5.03×, zsv 6.05×, csv-parser (C++) 7.25×, libcsv 14.9×." width="880">
  </picture>
</p>

SonicSV is faster in 36 of the 36 parser-and-corpus pairs, each with p < 0.001 after Holm's correction (Wilcoxon signed-rank test on 30 matched rounds), and it was the faster of the pair in every single round.

<details>
<summary><b>Numbers behind the charts</b></summary>

Median throughput, GB/s:

| Parser | numeric | mixed | wide | quoted | text | long | geo. mean |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| SonicSV | **3.72** | **3.52** | **1.99** | **3.76** | **4.70** | **14.1** | **4.32** |
| simd-csv (Rust) | 2.20 | 2.57 | 0.98 | 0.87 | 3.34 | 6.84 | 2.19 |
| csv (Rust) | 0.78 | 1.16 | 0.40 | 0.99 | 1.40 | 2.03 | 1.00 |
| encoding/csv (Go) | 0.48 | 0.77 | 0.25 | 0.69 | 1.87 | 3.35 | 0.86 |
| zsv | 0.75 | 0.98 | 0.48 | 0.67 | 0.51 | 1.10 | 0.71 |
| csv-parser (C++) | 0.33 | 0.48 | 0.35 | 0.39 | 0.98 | 2.19 | 0.60 |
| libcsv | 0.28 | 0.28 | 0.24 | 0.31 | 0.32 | 0.31 | 0.29 |

How many times faster SonicSV is (time of the other parser divided by SonicSV's, median over matched rounds). Every entry has a Holm-adjusted p below 0.001 unless marked: `*` below 0.05, `ns` not significant.

| SonicSV vs | numeric | mixed | wide | quoted | text | long | geo. mean (95% CI) |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| simd-csv (Rust) | 1.68× | 1.37× | 2.03× | 4.31× | 1.41× | 2.06× | 1.97× (1.97 to 1.97) |
| csv (Rust) | 4.77× | 3.03× | 4.93× | 3.81× | 3.34× | 6.96× | 4.30× (4.30 to 4.31) |
| encoding/csv (Go) | 7.83× | 4.56× | 7.82× | 5.45× | 2.52× | 4.21× | 5.03× (5.02 to 5.03) |
| zsv | 4.94× | 3.60× | 4.17× | 5.63× | 9.18× | 12.8× | 6.05× (6.05 to 6.06) |
| csv-parser (C++) | 11.4× | 7.34× | 5.73× | 9.75× | 4.79× | 6.44× | 7.25× (7.17 to 7.27) |
| libcsv | 13.4× | 12.5× | 8.18× | 12.0× | 14.6× | 45.7× | 14.9× (14.9 to 14.9) |

Per-corpus confidence intervals, raw p-values and the share of rounds SonicSV won are in [`benchmark/results/`](benchmark/results).

</details>

<details>
<summary><b>The six corpora</b></summary>

Generated by [`benchmark/compare/gen_data.py`](benchmark/compare/gen_data.py) with fixed seeds, 64 MB each, LF row ends, RFC 4180 quoting.

| Corpus | Shape | What it stresses |
| --- | --- | --- |
| `numeric` | 10 numeric columns, about 6 bytes per field | Per-field cost: a delimiter every few bytes |
| `mixed` | 12 columns: ids, names, emails, dates, amounts, a note that is quoted when it holds a comma or a quote | A typical export, with a quoted field in about one row out of four |
| `wide` | 60 columns of 0 to 7 bytes, 15% empty | The densest delimiters |
| `quoted` | 8 columns, every field quoted, some `""` escapes | Quote handling on every field |
| `text` | 4 columns, the last a long quoted text with commas, `""` escapes and line breaks | Long quoted fields and unescaping |
| `long` | 6 unquoted columns of 60 to 240 bytes | Raw scanning speed |

</details>

<details>
<summary><b>Method and statistics</b></summary>

- **Rounds.** Every round runs every parser on every corpus once, each in a fresh process, in a freshly shuffled order. Slow drift (thermal throttling, other programs) therefore lands on all parsers alike, and each round is a matched block. 30 rounds for the one-thread tier, 16 for the file-to-columns tier, 10 for thread scaling.
- **One sample.** A process loads the file, parses it once untimed, then 5 times timed. Its sample is the fastest timed parse, the estimate least disturbed by other load on the machine.
- **Throughput.** Median over rounds. The 95% confidence interval is a percentile bootstrap over rounds (10,000 resamples).
- **Speedup.** For each round, the other parser's time divided by SonicSV's; the figure is the median over rounds, with the same bootstrap for its interval. The summary across corpora is a geometric mean.
- **Test.** Two-sided Wilcoxon signed-rank test on the per-round log ratios, with Holm's correction over all 36 comparisons of the tier. The effect size reported next to it is the share of rounds in which SonicSV was the faster of the pair.
- **Parsers.** zsv 1.4.4 (push API), `simd-csv` 0.19.0 and `csv` 1.4.0 (Rust 1.97, `ByteRecord` reuse), csv-parser 5.10.2 (`parse_unsafe`, the zero-copy entry point), Go 1.27 `encoding/csv` (`ReuseRecord`), libcsv 3.0.3. The adapters are in [`benchmark/compare/adapters/`](benchmark/compare/adapters).
- **Limits.** One machine, one architecture: these are NEON numbers, and nothing here says how the x86-64 paths compare. The corpora are synthetic. The machine was a laptop with nothing else running, not an isolated bench host: a round only started once the 1-minute load average was low (1.9 to 3.3 at round start for the one-thread tier, 2.2 to 3.5 for the multi-core tiers, part of it the benchmark itself).

</details>

### From a file to columns, all cores

A tokenizer and a dataframe reader do different amounts of work, so this tier gives everyone the same heavier job: read a file from disk and build one string column per CSV column in memory, with type inference off. SonicSV does it with a row callback that appends every field to per-column buffers (the bytes back to back plus 32-bit end offsets, the layout of Arrow's string type). The page cache is warm for everyone. "SonicSV (all cores)" is `enable_parallel` with `parallel_unordered`, which is [off by default](#multithreading); "SonicSV (1 thread)" is the default configuration.

<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="img/bench-readers-dark.svg">
    <img src="img/bench-readers-light.svg" alt="Three small bar charts (numeric, mixed, text) of file-to-columns throughput in GB/s. Geometric means: SonicSV (all cores) 6.12, polars 3.48, pyarrow 2.11, SonicSV (1 thread) 1.91, DuckDB 0.80, pandas 0.17, Python's `csv` module 0.14." width="880">
  </picture>
</p>

With all cores and `parallel_unordered`, SonicSV builds columns at 6.12 GB/s (geometric mean), against 3.48 for polars, the fastest of the dataframe readers here. It is ahead on each of the three corpora, significantly so: `numeric` 4.99 GB/s against 3.42 for polars; `mixed` 5.48 GB/s against 3.23 for polars; `text` 8.39 GB/s against 3.81 for polars. On one thread SonicSV reaches 1.91 GB/s, ahead of DuckDB and 11.4× pandas. Read this for what it is: the dataframe libraries build richer structures (validity bitmaps, string views, one table) and can also infer types, which SonicSV leaves to you; here SonicSV returns one set of columns per worker thread.

<details>
<summary><b>Numbers behind the chart</b></summary>

Median throughput, GB/s (16 matched rounds):

| Parser | numeric | mixed | text | geo. mean |
| --- | ---: | ---: | ---: | ---: |
| SonicSV (all cores) | **4.99** | **5.48** | **8.39** | **6.12** |
| polars | 3.42 | 3.23 | 3.81 | 3.48 |
| pyarrow | 1.98 | 3.19 | 1.48 | 2.11 |
| SonicSV (1 thread) | **1.37** | **1.67** | **3.04** | **1.91** |
| DuckDB | 1.03 | 1.17 | 0.42 | 0.80 |
| pandas | 0.10 | 0.19 | 0.26 | 0.17 |
| csv (Python stdlib) | 0.12 | 0.13 | 0.18 | 0.14 |

polars 2.2.0, pyarrow 27.0.0, DuckDB 2.0.1, pandas 3.1.2, CPython 3.13. Reader calls are in [`benchmark/compare/adapters/readers.py`](benchmark/compare/adapters/readers.py); the SonicSV side is [`columnar.c`](benchmark/compare/adapters/columnar.c). SonicSV on all cores uses `parallel_unordered` and returns one set of columns per worker, as the dataframe readers return chunked columns. On `text`, pyarrow runs with `newlines_in_values=True` and DuckDB with `parallel=false`: its parallel scanner rejects a file with line breaks inside quoted fields.

How many times faster SonicSV on all cores is (every entry has a Holm-adjusted p below 0.001 unless marked: `*` below 0.05, `ns` not significant):

| SonicSV vs | numeric | mixed | text | geo. mean (95% CI) |
| --- | ---: | ---: | ---: | ---: |
| polars | 1.47× | 1.67× | 2.27× | 1.77× (1.74 to 1.81) |
| pyarrow | 2.52× | 1.73× | 5.76× | 2.93× (2.82 to 2.99) |
| DuckDB | 4.76× | 4.65× | 20.4× | 7.67× (7.43 to 7.78) |
| pandas | 50.8× | 29.4× | 33.4× | 36.8× (36.1 to 37.3) |
| csv (Python stdlib) | 43.8× | 41.7× | 47.0× | 44.1× (43.0 to 44.6) |

</details>

### Scaling with threads

<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="img/bench-scaling-dark.svg">
    <img src="img/bench-scaling-light.svg" alt="Line chart of SonicSV column-building throughput against worker threads. numeric: 1 threads 1.36 GB/s, 2 threads 2.20 GB/s, 3 threads 2.95 GB/s, 4 threads 3.63 GB/s, 6 threads 4.30 GB/s, 8 threads 4.99 GB/s; mixed: 1 threads 1.68 GB/s, 2 threads 2.34 GB/s, 3 threads 3.31 GB/s, 4 threads 4.04 GB/s, 6 threads 4.85 GB/s, 8 threads 5.53 GB/s; text: 1 threads 3.04 GB/s, 2 threads 4.59 GB/s, 3 threads 6.04 GB/s, 4 threads 7.29 GB/s, 6 threads 8.28 GB/s, 8 threads 8.84 GB/s." width="880">
  </picture>
</p>

The same column-building job with `parallel_unordered`, from 1 to 8 threads. On the four performance cores the gain is 2.4 to 2.7×; the four efficiency cores take it to 2.9 to 3.7×. The row callback, which does the copying, runs on the worker threads, so the work that scales is the callback's as much as the parser's.

<details>
<summary><b>Numbers behind the chart</b></summary>

Median throughput in GB/s, and the gain over one thread:

| Threads | numeric | mixed | text |
| ---: | ---: | ---: | ---: |
| 1 | 1.36 (1.0×) | 1.68 (1.0×) | 3.04 (1.0×) |
| 2 | 2.20 (1.6×) | 2.34 (1.4×) | 4.59 (1.5×) |
| 3 | 2.95 (2.2×) | 3.31 (2.0×) | 6.04 (2.0×) |
| 4 | 3.63 (2.7×) | 4.04 (2.4×) | 7.29 (2.4×) |
| 6 | 4.30 (3.2×) | 4.85 (2.9×) | 8.28 (2.7×) |
| 8 | 4.99 (3.7×) | 5.53 (3.3×) | 8.84 (2.9×) |

</details>

### Reproducing the benchmarks

```bash
make bench-compare
```

This fetches zsv, csv-parser and libcsv at pinned versions, builds every adapter, generates the corpora, runs all tiers (about half an hour), then recomputes the statistics and redraws the charts in `img/`. It needs a C and C++ compiler, `cargo`, `go`, `curl` and [`uv`](https://docs.astral.sh/uv/). Raw samples land in [`benchmark/results/`](benchmark/results); [`benchmark/compare/`](benchmark/compare) holds the generator, the driver and the analysis.

`make benchmark` runs the older, smaller SonicSV vs libcsv suite (needs libcsv installed).


<br>

## API

```c
// Lifecycle
csv_parser_t *csv_parser_create(const csv_parse_options_t *options);
csv_error_t   csv_parser_reset(csv_parser_t *parser);
void          csv_parser_destroy(csv_parser_t *parser);

// Parse
csv_error_t csv_parse_file  (csv_parser_t *p, const char *filename);
csv_error_t csv_parse_stream(csv_parser_t *p, FILE *stream);
csv_error_t csv_parse_string(csv_parser_t *p, const char *s);
csv_error_t csv_parse_buffer(csv_parser_t *p, const char *buf, size_t n, bool is_final);

// Callbacks
void csv_parser_set_row_callback  (csv_parser_t *p, csv_row_callback_t cb,   void *user_data);
void csv_parser_set_error_callback(csv_parser_t *p, csv_error_callback_t cb, void *user_data);

// Access
const csv_field_t *csv_get_field(const csv_row_t *row, size_t index);
size_t             csv_get_num_fields(const csv_row_t *row);

// Diagnostics
csv_stats_t csv_parser_get_stats(const csv_parser_t *parser);
void        csv_print_stats(const csv_parser_t *parser);
uint32_t    csv_get_simd_features(void);
const char *csv_error_string(csv_error_t error);
```

### Options

```c
csv_parse_options_t opts = csv_default_options();
opts.delimiter          = '\t';
opts.quote_char         = '"';
opts.trim_whitespace    = true;
opts.strict_mode        = true;
opts.max_field_size     = 1 * 1024 * 1024;   // 1 MB
opts.max_row_size       = 10 * 1024 * 1024;  // 10 MB
opts.buffer_size        = 128 * 1024;        // 128 KB
opts.max_memory_kb      = 0;                 // 0 = unlimited
opts.enable_parallel    = true;              // default false: parse large inputs on several threads
opts.num_threads        = 0;                 // <= 1: one worker per online CPU
opts.parallel_unordered = true;              // default false: also run the row callback on the worker
                                             // threads; it must then be thread-safe
```

### Field & Row

```c
typedef struct { const char *data; size_t size; bool quoted; } csv_field_t;
typedef struct { csv_field_t *fields; size_t num_fields;
                 uint64_t row_number; size_t byte_offset;
                 unsigned worker; } csv_row_t;
```

Field `data` is **not** null-terminated; always use `size`. `worker` is 0 unless `parallel_unordered` is set. The two multithreading options are explained in [Multithreading](#multithreading).


<br>

## Advanced Usage

The collapsible sections below cover edge features that most users won't need, but which are useful for streaming pipelines, long-running processes, memory-bounded environments, and diagnostics.

<details>
<summary><b>Streaming and chunked input (<code>csv_parse_buffer</code>)</b></summary>

Use `csv_parse_buffer` when data arrives in chunks (sockets, pipes, decompression, custom I/O). The parser holds incomplete rows across calls; pass `is_final = true` on the last chunk so any trailing row without a newline is flushed.

```c
csv_parser_t *p = csv_parser_create(NULL);
csv_parser_set_row_callback(p, on_row, NULL);

char buf[64 * 1024];
size_t n;
while ((n = read_chunk(buf, sizeof buf)) > 0) {
    if (csv_parse_buffer(p, buf, n, false) != CSV_OK) break;
}
csv_parse_buffer(p, NULL, 0, true);  // flush final partial row
csv_parser_destroy(p);
```

`csv_parse_string` is a convenience wrapper around this for null-terminated input. `csv_parse_stream` wraps a `FILE*` and `csv_parse_file` mmaps the file when possible (fall back to stream I/O via `opts.disable_mmap = true`).

</details>

<details>
<summary><b>Reusing a parser across files (<code>csv_parser_reset</code>)</b></summary>

`csv_parser_reset` clears parser state (row counter, statistics, internal buffers) without freeing pool allocations, so the next parse avoids reallocation. Useful in batch jobs and long-running services.

```c
csv_parser_t *p = csv_parser_create(NULL);
csv_parser_set_row_callback(p, on_row, NULL);

for (int i = 0; i < num_files; i++) {
    csv_parser_reset(p);
    csv_parse_file(p, files[i]);
}
csv_parser_destroy(p);
```

Callbacks survive a reset; options do not need to be reapplied.

</details>

<details>
<summary><b>Error callback and strict mode</b></summary>

By default the parser is lenient (RFC 4180 deviations are tolerated). Set `strict_mode = true` to surface malformed input as `CSV_ERROR_PARSE_ERROR`. Wire an error callback for per-row diagnostics — it receives the row number where the error occurred.

```c
void on_error(csv_error_t err, const char *msg, uint64_t row, void *ctx) {
    fprintf(stderr, "row %llu: %s (%s)\n",
            (unsigned long long)row, msg, csv_error_string(err));
}

csv_parse_options_t opts = csv_default_options();
opts.strict_mode = true;

csv_parser_t *p = csv_parser_create(&opts);
csv_parser_set_error_callback(p, on_error, NULL);
```

Parse functions also return a `csv_error_t`; the callback is for granular reporting, the return value is for control flow.

</details>

<details>
<summary><b>String pool (deduplicating repeated values)</b></summary>

When a column has low cardinality (categorical data, enum-like strings, repeated identifiers), interning saves memory and enables pointer-equality comparisons. The pool is independent of the parser; copy field bytes into it as you process rows.

```c
csv_string_pool_t *pool = csv_string_pool_create(1024);

void on_row(const csv_row_t *row, void *ctx) {
    csv_string_pool_t *p = ctx;
    const csv_field_t *f = csv_get_field(row, 0);
    const char *interned = csv_string_pool_intern(p, f->data, f->size);
    // 'interned' is null-terminated and stable for the pool's lifetime
}

csv_parser_set_row_callback(parser, on_row, pool);
// ... parse ...
csv_string_pool_clear(pool);    // reuse without realloc
csv_string_pool_destroy(pool);
```

Field `data` pointers from the row callback are **not** stable past the callback's return — always copy or intern values you need to keep.

</details>

<details>
<summary><b>Memory limits and large-field protection</b></summary>

For untrusted input, cap memory and field/row sizes to prevent a malformed file (e.g. a single unterminated quote) from exhausting RAM. Hitting a limit returns `CSV_ERROR_FIELD_TOO_LARGE`, `CSV_ERROR_ROW_TOO_LARGE`, or `CSV_ERROR_OUT_OF_MEMORY`.

```c
csv_parse_options_t opts = csv_default_options();
opts.max_field_size = 64 * 1024;        // 64 KB per field
opts.max_row_size   = 1 * 1024 * 1024;  // 1 MB per row
opts.max_memory_kb  = 256 * 1024;       // 256 MB total
```

`max_memory_kb = 0` (the default) means unlimited. Defaults for field/row sizes are 10 MB / 100 MB respectively — generous, but a determined attacker can still allocate a lot before hitting them.

</details>

<details>
<summary><b>Runtime SIMD detection</b></summary>

The parser auto-dispatches; you don't need to query SIMD features for correctness. `csv_get_simd_features` is a diagnostic — useful for logging which path a deployed binary actually took.

```c
uint32_t f = csv_get_simd_features();
printf("SIMD:%s%s%s%s%s\n",
    f & CSV_SIMD_AVX512 ? " AVX-512" : "",
    f & CSV_SIMD_AVX2   ? " AVX2"    : "",
    f & CSV_SIMD_SSE4_2 ? " SSE4.2"  : "",
    f & CSV_SIMD_NEON   ? " NEON"    : "",
    f & CSV_SIMD_SVE    ? " SVE"     : "");
```

Flags: `CSV_SIMD_NONE`, `CSV_SIMD_SSE4_2`, `CSV_SIMD_AVX2`, `CSV_SIMD_AVX512`, `CSV_SIMD_NEON`, `CSV_SIMD_SVE`. The result is a bitmask — multiple flags can be set on the same CPU. SVE is reported when the CPU has it; parsing on ARM64 uses the NEON path.

</details>

<details>
<summary><b>Statistics and throughput measurement</b></summary>

`csv_parser_get_stats` returns a struct with totals, throughput (MB/s), peak memory, SIMD-vs-scalar op counts, and average field/row sizes. `csv_print_stats` dumps the same to stdout — handy for benchmarking and regression checks.

```c
csv_parse_file(p, "data.csv");

csv_stats_t s = csv_parser_get_stats(p);
printf("%llu rows, %.1f MB/s, peak %u KB, %llu SIMD / %llu scalar\n",
       (unsigned long long)s.total_rows_parsed,
       s.throughput_mbps,
       s.peak_memory_kb,
       (unsigned long long)s.perf.simd_ops,
       (unsigned long long)s.perf.scalar_fallbacks);
```

Stats accumulate across `csv_parse_*` calls on the same parser; `csv_parser_reset` zeroes them.

</details>

<details>
<summary><b>Tuning options for unusual workloads</b></summary>

`csv_default_options()` is tuned for general-purpose workloads. Adjust when you have a specific shape:

| Option | When to change |
| --- | --- |
| `delimiter`, `quote_char` | TSV (`'\t'`), pipe-delimited, alternative quoting |
| `double_quote = false` | Backslash-escape dialects (non-RFC) |
| `trim_whitespace = true` | Tolerate sloppy producers; costs a small per-field pass |
| `ignore_empty_lines = false` | Preserve blank rows (e.g. fixed schemas with optional sections) |
| `buffer_size` | Raise (1–4 MB) for huge files; lower for low-latency streaming |
| `disable_mmap = true` | Special filesystems, FUSE, or when you need stream semantics |
| `enable_prefetch = false` | Tiny files where prefetch overhead exceeds benefit |
| `force_alignment = false` | Embedded targets where aligned alloc is expensive |

`enable_parallel`, `num_threads`, `parallel_unordered`: see [Multithreading](#multithreading).

</details>


<br>

## Thread Safety

Each `csv_parser_t` is independent and safe to use concurrently across threads. Do not share a single instance without external synchronization. With `enable_parallel`, a parse uses internal worker threads, but callbacks still run on the thread that called the parse function. Only if you also set `parallel_unordered` (off by default) do they run on the workers, and your callback must then be thread-safe: see [Multithreading](#multithreading).


<br>

## Platforms

| Architecture | Path | Selected |
| --- | --- | --- |
| x86-64 | SSE4.2, AVX, AVX2, AVX-512 | At run time, from CPUID |
| ARM64 | NEON | Always present on ARM64 |
| Anything else | Scalar, 8 bytes at a time | At compile time |

Tested in CI on Linux (x86-64 with GCC and Clang, every x86 SIMD tier under QEMU, ARM64), macOS and Windows (MSVC), as C99, C11 and C17 and as C++11, C++17 and C++20.


<br>

## Testing

```bash
make test          # unit tests
make test-compat   # C99/C11/C17, C++11/17/20, scalar-only, no-parallel, static: all with -Wpedantic -Werror
make fuzz          # differential fuzzer; FUZZ_ARGS="--seed 7 --iters 1000000" for a longer run
```

The fuzzer generates random CSV (quotes in odd places, every row-end style, limits small enough to trigger errors) and checks that every entry point, sequential, streamed in arbitrary chunks, from a file, and in both parallel modes, returns exactly what a simple reference parser returns: rows, fields, quoted flags, row numbers, byte offsets, error codes and statistics.


<br>

## License

MIT — see `sonicsv.h`.
