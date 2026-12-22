/*
 * ============================================================================
 * SonicSV - Ultra-Fast SIMD-Accelerated CSV Parser
 * ============================================================================
 * Version: 4.0.0 | Single-header | C11 | MIT License
 *
 * A blazing-fast CSV parser that automatically uses SIMD instructions
 * (SSE4.2, AVX2, AVX-512, NEON) for maximum performance. Achieves
 * up to 6 GB/s parsing speed on modern hardware.
 *
 * Copyright (c) 2025 JHG Natter

 * ============================================================================
 * LICENSE (MIT)
 * ============================================================================
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
 * FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS
 * IN THE SOFTWARE.
 *
 * ============================================================================
 *
 * QUICK START
 * ============================================================================
 *
 * In exactly ONE .c file, define SONICSV_IMPLEMENTATION before including:
 *
 *     #define SONICSV_IMPLEMENTATION
 *     #include "sonicsv.h"
 *
 * Other files just `#include "sonicsv.h"`.
 *
 * On POSIX systems, build with `-D_POSIX_C_SOURCE=200809L -D_DEFAULT_SOURCE`
 * so clock_gettime / posix_madvise / madvise / MADV_* are visible. The
 * header has matching #defines as a fallback, but they have to be visible
 * before any system header — passing them on the command line is the
 * reliable spelling.
 *
 * Minimal usage — parse a file, print every field:
 *
 *     static void on_row(const csv_row_t *row, void *ctx) {
 *         (void)ctx;
 *         for (size_t i = 0; i < row->num_fields; i++) {
 *             const csv_field_t *f = csv_get_field(row, i);
 *             printf("%.*s%c", (int)f->size, f->data,
 *                    i + 1 == row->num_fields ? '\n' : '\t');
 *         }
 *     }
 *
 *     int main(void) {
 *         csv_parser_t *p = csv_parser_create(NULL);
 *         csv_parser_set_row_callback(p, on_row, NULL);
 *         csv_parse_file(p, "data.csv");
 *         csv_parser_destroy(p);
 *     }
 *
 * Field data is NOT null-terminated — always use (f->data, f->size).
 *
 * Custom options (TSV, strict mode, larger I/O buffer):
 *
 *     csv_parse_options_t opts = csv_default_options();
 *     opts.delimiter   = '\t';
 *     opts.strict_mode = true;
 *     opts.buffer_size = 256 * 1024;
 *     csv_parser_t *p  = csv_parser_create(&opts);
 *
 * Streaming a FILE* (chunks, no full load):
 *
 *     FILE *fp = fopen("huge.csv", "rb");
 *     csv_parse_stream(p, fp);
 *     fclose(fp);
 *
 * Each csv_parser_t is independent and thread-safe to use concurrently.
 *
 * PARALLEL PARSING
 *
 * Large inputs can be parsed on several threads (pthreads on POSIX, native
 * threads on Windows; where threads are unavailable the option is accepted
 * and parsing stays sequential):
 *
 *     opts.enable_parallel = true;
 *     opts.num_threads     = 0;     // <= 1: one worker per online CPU
 *
 * This applies to csv_parse_file, csv_parse_string and
 * csv_parse_buffer(..., is_final = true) when the input is at least 4 MiB and
 * the parser is at a row boundary. Streaming (is_final = false,
 * csv_parse_stream) and smaller inputs stay sequential. The results are those
 * of the sequential parse — rows, fields, quoted flags, row numbers, byte
 * offsets, errors and statistics totals — and the row callback is still
 * called from the calling thread, one row at a time, in input order, so it
 * doesn't have to be thread-safe. Buffered chunks (3 per worker, about 1 MiB
 * of input each) use memory that max_memory_kb doesn't count.
 *
 * That in-order delivery is one thread's work: the more the callback does per
 * row, the less the extra threads help. To spread the callback's work over
 * the cores as well, also set
 *
 *     opts.parallel_unordered = true;
 *
 * The row callback then runs on the worker threads: the rows of a chunk
 * (about 1 MiB of input) arrive in order on one thread, chunks arrive
 * concurrently and in any order. Rows, fields, row numbers, byte offsets,
 * errors and statistics are still exactly those of the sequential parse; only
 * the order of the calls differs. The callback must be thread-safe.
 * row->worker is the index of the calling worker (below num_threads when it
 * is set, below SONICSV_PARALLEL_MAX_THREADS otherwise): index per-thread
 * state with it instead of locking, and use row->row_number or
 * row->byte_offset to restore the input order. Rows that the workers could
 * not take (the sequential fallback, see the implementation notes) are
 * delivered on the calling thread, as worker 0, after every worker has
 * returned. One chunk per worker is buffered.
 *
 * C++: both the public header and `#define SONICSV_IMPLEMENTATION` compile
 * directly in standard C++11/14/17/20/23 as well as C99/C11/C17/C23. You may
 * either define SONICSV_IMPLEMENTATION in one `.cpp` file or in a separate
 * `.c` translation unit linked alongside your C++ objects.
 *
 * ============================================================================
 */

 #ifndef SONICSV_H
 #define SONICSV_H

 #if !defined(_WIN32)
 // POSIX 2008 (200809L) is needed for posix_madvise() and other interfaces;
 // on glibc, madvise() / MADV_* additionally require _DEFAULT_SOURCE.
 #  ifndef _POSIX_C_SOURCE
 #  define _POSIX_C_SOURCE 200809L
 #  endif
 #  ifndef _DEFAULT_SOURCE
 #  define _DEFAULT_SOURCE
 #  endif
 #  ifndef _ISOC11_SOURCE
 #  define _ISOC11_SOURCE
 #  endif
 #endif

 #if defined(_MSC_VER) && !defined(_CRT_SECURE_NO_WARNINGS)
 #  define _CRT_SECURE_NO_WARNINGS
 #endif

 #include <stdbool.h>
 #include <stddef.h>
 #include <stdint.h>
 #include <stdio.h>
 #include <stdlib.h>
 #include <string.h>
 #include <time.h>

 #ifdef __cplusplus
 extern "C" {
 #endif
 
 #define SONICSV_VERSION_MAJOR 4
 #define SONICSV_VERSION_MINOR 0
 #define SONICSV_VERSION_PATCH 0

 /* Optional visibility/linkage qualifier for public API functions (e.g.
  * #define SONICSV_STATIC  or  #define SONICSV_API __declspec(dllexport)). */
 #ifndef SONICSV_API
 #  ifdef SONICSV_STATIC
 #    if defined(__GNUC__) || defined(__clang__)
 #      define SONICSV_API static __attribute__((unused))
 #    else
 #      define SONICSV_API static
 #    endif
 #  else
 #    define SONICSV_API
 #  endif
 #endif
 
 // Enhanced compiler hints and target attributes for better SIMD compilation
 #if defined(__GNUC__) || defined(__clang__)
 #define sonicsv_likely(x)   __builtin_expect(!!(x), 1)
 #define sonicsv_unlikely(x) __builtin_expect(!!(x), 0)
 #define sonicsv_always_inline __attribute__((always_inline)) inline
 #define sonicsv_prefetch_read(ptr, offset) __builtin_prefetch((char*)(ptr) + (offset), 0, 3)
 #define sonicsv_prefetch_write(ptr, offset) __builtin_prefetch((char*)(ptr) + (offset), 1, 3)
 #define sonicsv_assume_aligned(ptr, align) __builtin_assume_aligned(ptr, align)
 #define sonicsv_force_inline __attribute__((always_inline, flatten)) inline
 #define sonicsv_hot __attribute__((hot))
 #define sonicsv_cold __attribute__((cold))
 #define sonicsv_noinline __attribute__((noinline))
 #define sonicsv_aligned(n) __attribute__((aligned(n)))
 #define SONICSV_TARGET(x) __attribute__((target(x)))
 #define SONICSV_THREAD_LOCAL __thread
 #elif defined(_MSC_VER)
 #define sonicsv_likely(x)   (x)
 #define sonicsv_unlikely(x) (x)
 #define sonicsv_always_inline __forceinline
 #define sonicsv_prefetch_read(ptr, offset) ((void)0)
 #define sonicsv_prefetch_write(ptr, offset) ((void)0)
 #define sonicsv_assume_aligned(ptr, align) (ptr)
 #define sonicsv_force_inline __forceinline
 #define sonicsv_hot
 #define sonicsv_cold
 #define sonicsv_noinline __declspec(noinline)
 #define sonicsv_aligned(n) __declspec(align(n))
 // MSVC has no per-function target attribute. The intrinsics compile if the
 // global /arch flag enables them; SONICSV_TARGET() expands to nothing so
 // call sites stay syntactically valid.
 #define SONICSV_TARGET(x)
 #define SONICSV_THREAD_LOCAL __declspec(thread)
 #else
 #define sonicsv_likely(x)   (x)
 #define sonicsv_unlikely(x) (x)
 #define sonicsv_always_inline inline
 #define sonicsv_prefetch_read(ptr, offset) ((void)0)
 #define sonicsv_prefetch_write(ptr, offset) ((void)0)
 #define sonicsv_assume_aligned(ptr, align) (ptr)
 #define sonicsv_force_inline inline
 #define sonicsv_hot
 #define sonicsv_cold
 #define sonicsv_noinline
 #define sonicsv_aligned(n)
 #define SONICSV_TARGET(x)
 #if defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L && !defined(__STDC_NO_THREADS__)
 #define SONICSV_THREAD_LOCAL _Thread_local
 #else
 #define SONICSV_THREAD_LOCAL
 #endif
 #endif

 // Portable bit-scan wrappers. GCC/Clang have __builtin_ctz/ctzll/clzll;
 // MSVC has _BitScanForward/_BitScanForward64. We expose sonicsv_ctz32 and
 // sonicsv_ctz64; behavior on a zero argument is undefined (matches the
 // GCC builtins) — every call site already gates on `mask != 0`.
 #if defined(__GNUC__) || defined(__clang__)
 #define sonicsv_ctz32(x) ((int)__builtin_ctz((unsigned int)(x)))
 #define sonicsv_ctz64(x) ((int)__builtin_ctzll((unsigned long long)(x)))
 #define sonicsv_clz64(x) ((int)__builtin_clzll((unsigned long long)(x)))
 #elif defined(_MSC_VER)
 #include <intrin.h>
 static sonicsv_always_inline int sonicsv_ctz32(unsigned int x) {
     unsigned long idx;
     _BitScanForward(&idx, x);
     return (int)idx;
 }
 static sonicsv_always_inline int sonicsv_ctz64(unsigned long long x) {
     unsigned long idx;
 #if defined(_M_X64) || defined(_M_ARM64)
     _BitScanForward64(&idx, x);
 #else
     // 32-bit MSVC: split into halves.
     if ((unsigned int)x) { _BitScanForward(&idx, (unsigned int)x); return (int)idx; }
     _BitScanForward(&idx, (unsigned int)(x >> 32));
     return (int)idx + 32;
 #endif
     return (int)idx;
 }
 static sonicsv_always_inline int sonicsv_clz64(unsigned long long x) {
     unsigned long idx;
 #if defined(_M_X64) || defined(_M_ARM64)
     _BitScanReverse64(&idx, x);
     return 63 - (int)idx;
 #else
     unsigned int hi = (unsigned int)(x >> 32);
     if (hi) { _BitScanReverse(&idx, hi); return 31 - (int)idx; }
     _BitScanReverse(&idx, (unsigned int)x);
     return 63 - (int)idx;
 #endif
 }
 #else
 // Portable fallback (slow). Only hit if neither GCC/Clang nor MSVC.
 static sonicsv_always_inline int sonicsv_ctz32(unsigned int x) {
     int c = 0;
     while (!(x & 1u)) { x >>= 1; c++; }
     return c;
 }
 static sonicsv_always_inline int sonicsv_ctz64(unsigned long long x) {
     int c = 0;
     while (!(x & 1ULL)) { x >>= 1; c++; }
     return c;
 }
 static sonicsv_always_inline int sonicsv_clz64(unsigned long long x) {
     int c = 0;
     while (!(x & (1ULL << 63))) { x <<= 1; c++; }
     return c;
 }
 #endif

 // Cache line size for optimal prefetching
 #define SONICSV_CACHE_LINE_SIZE 64
 #define SONICSV_PREFETCH_DISTANCE (8 * SONICSV_CACHE_LINE_SIZE)
 
 // SIMD feature flags
 #define CSV_SIMD_NONE 0x00
 #define CSV_SIMD_SSE4_2 0x01
 #define CSV_SIMD_AVX2 0x02
 #define CSV_SIMD_NEON 0x04
 #define CSV_SIMD_AVX512 0x08
 #define CSV_SIMD_SVE 0x10
 #define CSV_SIMD_AVX 0x20
 #define CSV_SIMD_PCLMUL 0x40
 
 // Endianness detection
 #if defined(__BYTE_ORDER__)
     #if __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
         #define SONICSV_LITTLE_ENDIAN 1
         #define SONICSV_BIG_ENDIAN 0
     #elif __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
         #define SONICSV_LITTLE_ENDIAN 0
         #define SONICSV_BIG_ENDIAN 1
     #endif
 #elif defined(__LITTLE_ENDIAN__) || defined(_WIN32) || defined(_M_IX86) || \
       defined(_M_X64) || defined(_M_ARM64) || defined(_M_ARM) || \
       defined(__ARMEL__) || defined(__THUMBEL__) || defined(__AARCH64EL__) || \
       defined(_MIPSEL) || defined(__MIPSEL) || defined(__MIPSEL__) || \
       defined(__x86_64__) || defined(__i386__) || defined(_X86_) || defined(__X86__) || \
       defined(__riscv) || defined(__wasm__) || defined(__EMSCRIPTEN__)
     #define SONICSV_LITTLE_ENDIAN 1
     #define SONICSV_BIG_ENDIAN 0
 #else
     #define SONICSV_LITTLE_ENDIAN 0
     #define SONICSV_BIG_ENDIAN 1
 #endif
 
 // Byte swapping for big-endian support (used in NEON path)
 #if SONICSV_BIG_ENDIAN
 static sonicsv_always_inline uint64_t csv_bswap64(uint64_t x) {
     return ((x & 0xFF00000000000000ULL) >> 56) | ((x & 0x00FF000000000000ULL) >> 40) |
            ((x & 0x0000FF0000000000ULL) >> 24) | ((x & 0x000000FF00000000ULL) >> 8)  |
            ((x & 0x00000000FF000000ULL) << 8)  | ((x & 0x0000000000FF0000ULL) << 24) |
            ((x & 0x000000000000FF00ULL) << 40) | ((x & 0x00000000000000FFULL) << 56);
 }
 #endif
 
 // Architecture detection with proper alignment.
 //
 // AVX-512 compilation is gated:
 //   - GCC needs >= 4.9 for AVX-512 intrinsics
 //   - Clang needs >= 3.7
 //   - MSVC has supported them since at least VS 2017 (15.3, _MSC_VER >= 1911)
 // Users on older toolchains may also opt out by defining
 // SONICSV_DISABLE_AVX512 before including this header.
 #if !defined(SONICSV_DISABLE_SIMD) && (defined(__x86_64__) || defined(_M_X64))
#if defined(__GNUC__) || defined(__clang__)
#define HAVE_SSE4_2
#define HAVE_AVX
#define HAVE_AVX2
#define HAVE_PCLMUL
#  if !defined(SONICSV_DISABLE_AVX512) && \
      ((defined(__clang_major__) && (__clang_major__ > 3 || (__clang_major__ == 3 && __clang_minor__ >= 7))) || \
       (defined(__GNUC__) && !defined(__clang__) && (__GNUC__ > 4 || (__GNUC__ == 4 && __GNUC_MINOR__ >= 9))))
#    define HAVE_AVX512
#  endif
#include <immintrin.h>
#include <nmmintrin.h>
#include <cpuid.h>
#elif defined(_MSC_VER)
// MSVC accepts many x86 intrinsics even when the translation unit is compiled
// without matching /arch flags. Enable SIMD automatically when /arch:AVX,
// /arch:AVX2, /arch:AVX512, or SONICSV_MSVC_ENABLE_SIMD is active, while
// keeping plain /O2 safe (SWAR-accelerated).
#include <intrin.h>
#  if defined(SONICSV_MSVC_ENABLE_SIMD) || defined(__AVX__) || defined(__AVX2__) || defined(__AVX512F__)
#    define HAVE_SSE4_2
#    define HAVE_AVX
#    define HAVE_PCLMUL
#    if defined(SONICSV_MSVC_ENABLE_SIMD) || defined(__AVX2__) || defined(__AVX512F__)
#      define HAVE_AVX2
#    endif
#    if !defined(SONICSV_DISABLE_AVX512) && _MSC_VER >= 1911 && \
        (defined(SONICSV_MSVC_ENABLE_SIMD) || (defined(__AVX512F__) && defined(__AVX512BW__)))
#      define HAVE_AVX512
#    endif
#    include <immintrin.h>
#  endif
 #endif
 #define SONICSV_SIMD_ALIGN 32
 #endif
 
 #if !defined(SONICSV_DISABLE_SIMD) && (defined(__aarch64__) || defined(_M_ARM64))
 #define HAVE_NEON
 #if defined(_MSC_VER) && !defined(__clang__)
 #include <arm64_neon.h>
 #else
 #include <arm_neon.h>
 #endif
 #define SONICSV_SIMD_ALIGN 16
 #if defined(__ARM_FEATURE_SVE)
 #define HAVE_SVE
 #include <arm_sve.h>
 #endif
 #endif
 
 #ifndef SONICSV_SIMD_ALIGN
 #define SONICSV_SIMD_ALIGN 16
 #endif
 
/*
 * Error codes returned by all parsing functions.
 * Check return values and use csv_error_string() for human-readable messages.
 */
typedef enum {
  CSV_OK = 0,                     /* Success - no error */
  CSV_ERROR_INVALID_ARGS = -1,    /* NULL pointer or invalid parameter */
  CSV_ERROR_OUT_OF_MEMORY = -2,   /* Memory allocation failed */
  CSV_ERROR_PARSE_ERROR = -6,     /* Malformed CSV (strict mode only) */
  CSV_ERROR_FIELD_TOO_LARGE = -7, /* Field exceeds max_field_size */
  CSV_ERROR_ROW_TOO_LARGE = -8,   /* Row exceeds max_row_size */
  CSV_ERROR_IO_ERROR = -9         /* File I/O failure */
} csv_error_t;
 
/*
 * Parser configuration options.
 * Use csv_default_options() to get sensible defaults, then customize as needed.
 */
typedef struct {
  /* Basic CSV format settings */
  char delimiter;          /* Field separator character (default: ',') */
  char quote_char;         /* Quote character for escaping (default: '"') */
  bool double_quote;       /* Treat "" as escaped quote (default: true) */
  bool trim_whitespace;    /* Strip leading/trailing spaces (default: false) */
  bool ignore_empty_lines; /* Skip blank lines (default: true) */
  bool strict_mode;        /* Error on malformed CSV (default: false) */

  /* Size limits - prevents memory exhaustion on malformed input */
  size_t max_field_size;   /* Max bytes per field (default: 10MB) */
  size_t max_row_size;     /* Max bytes per row (default: 100MB) */
  size_t buffer_size;      /* I/O buffer size (default: 64KB) */
  size_t max_memory_kb;    /* Memory limit in KB, 0=unlimited (default: 0) */
  size_t current_memory;   /* Internal: current memory usage tracking */

  /* Performance tuning */
  bool disable_mmap;       /* Force stream I/O instead of mmap (default: false) */
  int num_threads;         /* Worker threads for enable_parallel; <= 1 = one per online CPU (default: 1) */
  bool enable_parallel;    /* Parse large complete buffers/files on several threads (default: false).
                              Results, callback order and stats match the sequential parse; the row
                              callback still runs on the calling thread, unless parallel_unordered
                              is also set. See "PARALLEL PARSING" at the top of this header. */
  bool parallel_unordered; /* With enable_parallel: run the row callback on the worker threads
                              (default: false). Same rows, row numbers and byte offsets, but chunks
                              of rows arrive concurrently and out of input order, so the callback
                              must be thread-safe. row->worker identifies the calling worker. */
  bool enable_prefetch;    /* Use CPU prefetch hints (default: true) */
  size_t prefetch_distance;/* Prefetch lookahead in bytes */
  bool force_alignment;    /* Force SIMD-aligned allocations (default: true) */
} csv_parse_options_t;
 
/*
 * A single CSV field (cell).
 * Access via csv_get_field(row, index).
 *
 * IMPORTANT: 'data' is NOT null-terminated for unquoted fields!
 * Always use 'size' to determine the field length.
 * Example: printf("%.*s", (int)field->size, field->data);
 */
typedef struct sonicsv_aligned(8) {
  const char *data;  /* Pointer to field content */
  size_t size;       /* Length in bytes (use this, not strlen!) */
  bool quoted;       /* true if field was quoted in source CSV */
} csv_field_t;

/*
 * A parsed CSV row, passed to your row callback.
 * Contains an array of fields and metadata about the row.
 */
typedef struct sonicsv_aligned(8) {
  csv_field_t *fields;   /* Array of fields in this row */
  size_t num_fields;     /* Number of fields (columns) */
  uint64_t row_number;   /* 1-based row number in the file */
  size_t byte_offset;    /* Byte offset of this row in the input */
  unsigned worker;       /* Thread delivering the row: 0 on the calling thread; with
                            parallel_unordered, the worker's index (0 .. workers-1) */
} csv_row_t;
 
 // Enhanced statistics with memory and SIMD metrics
 typedef struct sonicsv_aligned(64) {
   uint64_t total_bytes_processed;
   uint64_t total_rows_parsed;
   uint64_t total_fields_parsed;
   uint64_t parse_time_ns;
   double throughput_mbps;
   uint32_t simd_acceleration_used;
   uint32_t peak_memory_kb;
   uint32_t errors_encountered;
   // Performance counters
   struct {
     uint64_t simd_ops;
     uint64_t scalar_fallbacks;
     double avg_field_size;
     double avg_row_size;
     double memory_efficiency;
   } perf;
 } csv_stats_t;
 
/* Opaque parser handle - create with csv_parser_create() */
typedef struct csv_parser csv_parser_t;

/* Opaque string pool handle - for string deduplication */
typedef struct csv_string_pool csv_string_pool_t;

/*
 * Callback function types.
 * Set these with csv_parser_set_row_callback() and csv_parser_set_error_callback().
 */

/* Called once for each parsed row */
typedef void (*csv_row_callback_t)(const csv_row_t *row, void *user_data);

/* Called when a parse error occurs */
typedef void (*csv_error_callback_t)(csv_error_t error, const char *message,
                                     uint64_t row_number, void *user_data);

/* ============================================================================
 * CORE API - Parser lifecycle and parsing functions
 * ============================================================================ */

/* Create a new parser. Pass NULL for default options, or customize. */
SONICSV_API csv_parser_t *csv_parser_create(const csv_parse_options_t *options);

/* Free all resources. Always call when done with a parser. */
SONICSV_API void csv_parser_destroy(csv_parser_t *parser);

/* Reset parser state for reuse (avoids reallocation). */
SONICSV_API csv_error_t csv_parser_reset(csv_parser_t *parser);

/* Set callback invoked for each parsed row. */
SONICSV_API void csv_parser_set_row_callback(csv_parser_t *parser, csv_row_callback_t callback, void *user_data);

/* Set callback invoked on parse errors. */
SONICSV_API void csv_parser_set_error_callback(csv_parser_t *parser, csv_error_callback_t callback, void *user_data);

/* Parse a raw buffer. Set is_final=true for the last chunk. */
SONICSV_API csv_error_t csv_parse_buffer(csv_parser_t *parser, const char *buffer, size_t size, bool is_final);

/* Parse an entire file (uses mmap for best performance). */
SONICSV_API csv_error_t csv_parse_file(csv_parser_t *parser, const char *filename);

/* Parse from a FILE* stream. */
SONICSV_API csv_error_t csv_parse_stream(csv_parser_t *parser, FILE *stream);

/* Parse a null-terminated string. */
SONICSV_API csv_error_t csv_parse_string(csv_parser_t *parser, const char *csv_string);

/* ============================================================================
 * UTILITY FUNCTIONS
 * ============================================================================ */

/* Get default options (call this, then modify as needed). */
SONICSV_API csv_parse_options_t csv_default_options(void);

/* Convert error code to human-readable string. */
SONICSV_API const char *csv_error_string(csv_error_t error);

/* Get detailed performance statistics. */
SONICSV_API csv_stats_t csv_parser_get_stats(const csv_parser_t *parser);

/* Print performance statistics to stdout. */
SONICSV_API void csv_print_stats(const csv_parser_t *parser);

/* Get detected SIMD features (bitmask of CSV_SIMD_* flags). */
SONICSV_API uint32_t csv_get_simd_features(void);

/* Get field at index from a row (returns NULL if index out of bounds). */
SONICSV_API const csv_field_t *csv_get_field(const csv_row_t *row, size_t index);

/* Get number of fields in a row. */
SONICSV_API size_t csv_get_num_fields(const csv_row_t *row);

/* ============================================================================
 * STRING POOL (optional) - For deduplicating repeated field values
 * ============================================================================ */

/* Create a string pool for interning repeated strings. */
SONICSV_API csv_string_pool_t *csv_string_pool_create(size_t initial_capacity);

/* Destroy a string pool and free all memory. */
SONICSV_API void csv_string_pool_destroy(csv_string_pool_t *pool);

/* Intern a string (returns existing pointer if already interned). The returned
 * pointer stays valid until csv_string_pool_clear or csv_string_pool_destroy. */
SONICSV_API const char *csv_string_pool_intern(csv_string_pool_t *pool, const char *str, size_t length);

/* Clear all interned strings (for reuse without reallocation). */
SONICSV_API void csv_string_pool_clear(csv_string_pool_t *pool);
 
 #ifdef __cplusplus
 }
 #endif
 
 #ifdef SONICSV_IMPLEMENTATION

/* ---------------------------------------------------------------------------
 * Atomics: prefer C11 <stdatomic.h>; fall back to a minimal Interlocked-based
 * shim for MSVC versions that don't ship it (or that are built without
 * /experimental:c11atomics or /std:c11). The shim covers exactly the subset
 * sonicsv uses: atomic_uint, atomic_size_t, _Atomic(uint64_t) and the
 * load / store / fetch_add / fetch_sub / compare_exchange_weak_explicit ops.
 * Assumes a 64-bit target (x64 or arm64) — all atomics are stored as 64-bit.
 *
 * Kept inside SONICSV_IMPLEMENTATION so the public header stays usable from
 * C++ TUs (which would otherwise see <stdatomic.h> conflict with <atomic>).
 * ------------------------------------------------------------------------- */
#if defined(__cplusplus)
// C++ mode: <stdatomic.h> conflicts with <atomic>. Map the C atomic spellings
// sonicsv uses onto the C++ std::atomic types so the implementation compiles
// from a C++ TU. Performance equivalent; semantics match.
#  include <atomic>
typedef std::atomic<unsigned int> atomic_uint;
typedef std::atomic<size_t> atomic_size_t;
typedef std::atomic<uint64_t> sonicsv_atomic_u64_t;
#  define _Atomic(T) std::atomic<T>
#  define memory_order_relaxed std::memory_order_relaxed
#  define memory_order_consume std::memory_order_consume
#  define memory_order_acquire std::memory_order_acquire
#  define memory_order_release std::memory_order_release
#  define memory_order_acq_rel std::memory_order_acq_rel
#  define memory_order_seq_cst std::memory_order_seq_cst
#  define atomic_load_explicit(p, mo) ((p)->load(mo))
#  define atomic_store_explicit(p, v, mo) ((p)->store((v), (mo)))
#  define atomic_fetch_add_explicit(p, v, mo) ((p)->fetch_add((v), (mo)))
#  define atomic_fetch_sub_explicit(p, v, mo) ((p)->fetch_sub((v), (mo)))
#  define atomic_compare_exchange_weak_explicit(p, exp, des, smo, fmo) \
       ((p)->compare_exchange_weak(*(exp), (des), (smo), (fmo)))
#  define SONICSV_ATOMIC_INIT(x) { (x) }
#elif defined(_MSC_VER) && !defined(__clang__) && defined(SONICSV_HAVE_STDATOMIC)
#  include <stdatomic.h>
typedef _Atomic(uint64_t) sonicsv_atomic_u64_t;
#elif defined(_MSC_VER) && !defined(__clang__)
#  include <intrin.h>

#  define memory_order_relaxed 0
#  define memory_order_consume 0
#  define memory_order_acquire 0
#  define memory_order_release 0
#  define memory_order_acq_rel 0
#  define memory_order_seq_cst 0

#  if defined(_M_X64) || defined(_M_ARM64)
typedef volatile long long atomic_uint;
typedef volatile long long atomic_size_t;
typedef volatile long long sonicsv_atomic_u64_t;

static __forceinline unsigned long long sonicsv__atomic_load(volatile long long *p) {
    return (unsigned long long)_InterlockedOr64(p, 0);
}
static __forceinline void sonicsv__atomic_store(volatile long long *p, unsigned long long v) {
    (void)_InterlockedExchange64(p, (long long)v);
}
static __forceinline unsigned long long sonicsv__atomic_addsub(volatile long long *p, long long d) {
    return (unsigned long long)_InterlockedExchangeAdd64(p, d);
}
static __forceinline int sonicsv__atomic_cas(volatile long long *p,
                                             unsigned long long *expected,
                                             unsigned long long desired) {
    long long prev = _InterlockedCompareExchange64(p, (long long)desired, (long long)*expected);
    if ((unsigned long long)prev == (unsigned long long)*expected) return 1;
    *expected = (unsigned long long)prev;
    return 0;
}
#    define atomic_load_explicit(p, mo) \
        ((void)(mo), sonicsv__atomic_load((volatile long long *)(p)))
#    define atomic_store_explicit(p, v, mo) \
        ((void)(mo), sonicsv__atomic_store((volatile long long *)(p), (unsigned long long)(v)))
#    define atomic_fetch_add_explicit(p, v, mo) \
        ((void)(mo), sonicsv__atomic_addsub((volatile long long *)(p), (long long)(v)))
#    define atomic_fetch_sub_explicit(p, v, mo) \
        ((void)(mo), sonicsv__atomic_addsub((volatile long long *)(p), -(long long)(v)))
#    define atomic_compare_exchange_weak_explicit(p, exp, des, smo, fmo) \
        ((void)(smo), (void)(fmo), \
         sonicsv__atomic_cas((volatile long long *)(p), \
                             (unsigned long long *)(exp), \
                             (unsigned long long)(des)))
#  else
/* 32-bit MSVC (x86/ARM32): use 32-bit Interlocked intrinsics for size_t/uint. */
typedef volatile long atomic_uint;
typedef volatile long atomic_size_t;
typedef volatile long sonicsv_atomic_u64_t;

static __forceinline unsigned long sonicsv__atomic_load32(volatile long *p) {
    return (unsigned long)_InterlockedOr(p, 0);
}
static __forceinline void sonicsv__atomic_store32(volatile long *p, unsigned long v) {
    (void)_InterlockedExchange(p, (long)v);
}
static __forceinline unsigned long sonicsv__atomic_addsub32(volatile long *p, long d) {
    return (unsigned long)_InterlockedExchangeAdd(p, d);
}
static __forceinline int sonicsv__atomic_cas32(volatile long *p,
                                               size_t *expected,
                                               size_t desired) {
    long prev = _InterlockedCompareExchange(p, (long)desired, (long)*expected);
    if ((size_t)(unsigned long)prev == *expected) return 1;
    *expected = (size_t)(unsigned long)prev;
    return 0;
}
#    define atomic_load_explicit(p, mo) \
        ((void)(mo), sonicsv__atomic_load32((volatile long *)(p)))
#    define atomic_store_explicit(p, v, mo) \
        ((void)(mo), sonicsv__atomic_store32((volatile long *)(p), (unsigned long)(v)))
#    define atomic_fetch_add_explicit(p, v, mo) \
        ((void)(mo), sonicsv__atomic_addsub32((volatile long *)(p), (long)(v)))
#    define atomic_fetch_sub_explicit(p, v, mo) \
        ((void)(mo), sonicsv__atomic_addsub32((volatile long *)(p), -(long)(v)))
#    define atomic_compare_exchange_weak_explicit(p, exp, des, smo, fmo) \
        ((void)(smo), (void)(fmo), \
         sonicsv__atomic_cas32((volatile long *)(p), (exp), (des)))
#  endif
#elif defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L && !defined(__STDC_NO_ATOMICS__)
#  include <stdatomic.h>
typedef _Atomic(uint64_t) sonicsv_atomic_u64_t;
#elif defined(__GNUC__) || defined(__clang__)
/* C99 or __STDC_NO_ATOMICS__ on GCC/Clang: use __atomic_* builtins so
 * -std=c99 -Wpedantic compiles cleanly without C11 _Atomic warnings. */
typedef unsigned int atomic_uint;
typedef size_t atomic_size_t;
typedef uint64_t sonicsv_atomic_u64_t;
#  define memory_order_relaxed __ATOMIC_RELAXED
#  define memory_order_consume __ATOMIC_CONSUME
#  define memory_order_acquire __ATOMIC_ACQUIRE
#  define memory_order_release __ATOMIC_RELEASE
#  define memory_order_acq_rel __ATOMIC_ACQ_REL
#  define memory_order_seq_cst __ATOMIC_SEQ_CST
#  define atomic_load_explicit(p, mo) __atomic_load_n((p), (mo))
#  define atomic_store_explicit(p, v, mo) __atomic_store_n((p), (v), (mo))
#  define atomic_fetch_add_explicit(p, v, mo) __atomic_fetch_add((p), (v), (mo))
#  define atomic_fetch_sub_explicit(p, v, mo) __atomic_fetch_sub((p), (v), (mo))
#  define atomic_compare_exchange_weak_explicit(p, exp, des, smo, fmo) \
       __atomic_compare_exchange_n((p), (exp), (des), 1, (smo), (fmo))
#else
/* Non-atomic fallback for freestanding / C99 toolchains without atomics. */
typedef unsigned int atomic_uint;
typedef size_t atomic_size_t;
typedef uint64_t sonicsv_atomic_u64_t;
#  define memory_order_relaxed 0
#  define memory_order_consume 0
#  define memory_order_acquire 0
#  define memory_order_release 0
#  define memory_order_acq_rel 0
#  define memory_order_seq_cst 0
#  define atomic_load_explicit(p, mo) ((void)(mo), *(p))
#  define atomic_store_explicit(p, v, mo) ((void)(mo), (*(p) = (v)))
#  define atomic_fetch_add_explicit(p, v, mo) ((void)(mo), (*(p) += (v)) - (v))
#  define atomic_fetch_sub_explicit(p, v, mo) ((void)(mo), (*(p) -= (v)) + (v))
#  define atomic_compare_exchange_weak_explicit(p, exp, des, smo, fmo) \
       ((void)(smo), (void)(fmo), (*(p) == *(exp) ? (*(p) = (des), 1) : (*(exp) = *(p), 0)))
#endif

#ifndef SONICSV_ATOMIC_INIT
#  define SONICSV_ATOMIC_INIT(x) (x)
#endif

// Platform-specific implementation includes
#ifdef _WIN32
#  ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#  define NOMINMAX
#  endif
#  include <windows.h>
#elif !defined(__wasi__) && !defined(__EMSCRIPTEN__) && !defined(SONICSV_NO_MMAP)
#  include <sys/mman.h>
#  include <sys/stat.h>
#  include <fcntl.h>
#  include <unistd.h>
#  include <errno.h>
#else
#  include <errno.h>
#endif

#if defined(__linux__) && defined(HAVE_SVE)
#  include <sys/auxv.h>
#endif

/* Parallel parsing (enable_parallel) uses pthreads on POSIX and Win32
 * SRWLOCK + CONDITION_VARIABLE + CreateThread on Windows. Define
 * SONICSV_NO_PARALLEL to compile the parallel path out (also disabled on
 * WASI / Emscripten where threading may be unavailable). */
#if !defined(SONICSV_NO_PARALLEL) && !defined(__wasi__) && !defined(__EMSCRIPTEN__)
#  define SONICSV_PARALLEL_SUPPORTED 1
#  ifdef _WIN32
     typedef SRWLOCK csv_mutex_t;
     typedef CONDITION_VARIABLE csv_cond_t;
     typedef HANDLE csv_thread_t;
     /* Thread entry points are `csv_thread_ret_t CSV_THREAD_CALL fn(void *)`:
      * CreateThread wants the stdcall convention, which matters on 32-bit x86
      * and has to sit on the function, not on its return type. */
     typedef DWORD csv_thread_ret_t;
#    define CSV_THREAD_CALL WINAPI
#    define CSV_THREAD_RET_NULL 0
     static sonicsv_always_inline int csv_mutex_init(csv_mutex_t *m) { InitializeSRWLock(m); return 0; }
     static sonicsv_always_inline void csv_mutex_destroy(csv_mutex_t *m) { (void)m; }
     static sonicsv_always_inline void csv_mutex_lock(csv_mutex_t *m) { AcquireSRWLockExclusive(m); }
     static sonicsv_always_inline void csv_mutex_unlock(csv_mutex_t *m) { ReleaseSRWLockExclusive(m); }
     static sonicsv_always_inline int csv_cond_init(csv_cond_t *c) { InitializeConditionVariable(c); return 0; }
     static sonicsv_always_inline void csv_cond_destroy(csv_cond_t *c) { (void)c; }
     static sonicsv_always_inline void csv_cond_wait(csv_cond_t *c, csv_mutex_t *m) { SleepConditionVariableSRW(c, m, INFINITE, 0); }
     static sonicsv_always_inline void csv_cond_signal(csv_cond_t *c) { WakeConditionVariable(c); }
     static sonicsv_always_inline void csv_cond_broadcast(csv_cond_t *c) { WakeAllConditionVariable(c); }
     static sonicsv_always_inline int csv_thread_create(csv_thread_t *t, LPTHREAD_START_ROUTINE fn, void *arg) {
         *t = CreateThread(NULL, 0, fn, arg, 0, NULL);
         return *t ? 0 : -1;
     }
     static sonicsv_always_inline void csv_thread_join(csv_thread_t t) {
         WaitForSingleObject(t, INFINITE);
         CloseHandle(t);
     }
#  else
#    include <pthread.h>
     typedef pthread_mutex_t csv_mutex_t;
     typedef pthread_cond_t csv_cond_t;
     typedef pthread_t csv_thread_t;
     typedef void *csv_thread_ret_t;
#    define CSV_THREAD_CALL
#    define CSV_THREAD_RET_NULL NULL
     static sonicsv_always_inline int csv_mutex_init(csv_mutex_t *m) { return pthread_mutex_init(m, NULL); }
     static sonicsv_always_inline void csv_mutex_destroy(csv_mutex_t *m) { pthread_mutex_destroy(m); }
     static sonicsv_always_inline void csv_mutex_lock(csv_mutex_t *m) { pthread_mutex_lock(m); }
     static sonicsv_always_inline void csv_mutex_unlock(csv_mutex_t *m) { pthread_mutex_unlock(m); }
     static sonicsv_always_inline int csv_cond_init(csv_cond_t *c) { return pthread_cond_init(c, NULL); }
     static sonicsv_always_inline void csv_cond_destroy(csv_cond_t *c) { pthread_cond_destroy(c); }
     static sonicsv_always_inline void csv_cond_wait(csv_cond_t *c, csv_mutex_t *m) { pthread_cond_wait(c, m); }
     static sonicsv_always_inline void csv_cond_signal(csv_cond_t *c) { pthread_cond_signal(c); }
     static sonicsv_always_inline void csv_cond_broadcast(csv_cond_t *c) { pthread_cond_broadcast(c); }
     static sonicsv_always_inline int csv_thread_create(csv_thread_t *t, void *(*fn)(void *), void *arg) {
         return pthread_create(t, NULL, fn, arg);
     }
     static sonicsv_always_inline void csv_thread_join(csv_thread_t t) { pthread_join(t, NULL); }
#  endif
#else
#  define SONICSV_PARALLEL_SUPPORTED 0
#endif

/* Parallel-parse tuning. These are internal knobs (the tests lower them to
 * exercise many chunk boundaries on small inputs); the defaults are what the
 * library is tuned and tested with.
 *   MIN_BYTES   inputs smaller than this are always parsed sequentially
 *   CHUNK_MIN / CHUNK_MAX  bounds of the per-task chunk size
 *   WINDOW      chunks in flight per worker thread (bounds buffered rows)
 *   MAX_THREADS cap on worker threads */
#ifndef SONICSV_PARALLEL_MIN_BYTES
#  define SONICSV_PARALLEL_MIN_BYTES ((size_t)4 << 20)
#endif
#ifndef SONICSV_PARALLEL_CHUNK_MIN
#  define SONICSV_PARALLEL_CHUNK_MIN ((size_t)128 << 10)
#endif
#ifndef SONICSV_PARALLEL_CHUNK_MAX
#  define SONICSV_PARALLEL_CHUNK_MAX ((size_t)1 << 20)
#endif
#ifndef SONICSV_PARALLEL_WINDOW
#  define SONICSV_PARALLEL_WINDOW 3
#endif
#ifndef SONICSV_PARALLEL_MAX_THREADS
#  define SONICSV_PARALLEL_MAX_THREADS 64
#endif

/* Portable monotonic clock: fills a struct timespec on all platforms. */
static sonicsv_always_inline void csv_clock_now(struct timespec *ts) {
#ifdef _WIN32
    LARGE_INTEGER freq, count;
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&count);
    ts->tv_sec  = (time_t)(count.QuadPart / freq.QuadPart);
    ts->tv_nsec = (long)(((count.QuadPart % freq.QuadPart) * 1000000000LL) / freq.QuadPart);
#else
    clock_gettime(CLOCK_MONOTONIC, ts);
#endif
}

/* Low-level platform allocator. csv_aligned_alloc already over-allocates by
 * alignment + header + back-pointer and aligns the returned user pointer
 * manually, so plain standard C malloc/free works identically on every target
 * (POSIX, Windows, WASI, C99, C++) and avoids posix_memalign overhead. */
static sonicsv_always_inline void *csv_sys_aligned_alloc(size_t bytes, size_t alignment) {
    (void)alignment;
    return malloc(bytes);
}

static sonicsv_always_inline void csv_sys_aligned_free(void *p) {
    free(p);
}
 
 // Memory allocation tracking with recycling
 typedef struct csv_alloc_header {
     size_t size;
     size_t alignment;
     uint32_t magic;
     struct csv_alloc_header* next;
     struct csv_alloc_header* prev;
 } csv_alloc_header_t;
 

// Safe multiplication to prevent integer overflow
static sonicsv_always_inline bool csv_safe_mul(size_t a, size_t b, size_t *result) {
    if (b != 0 && a > SIZE_MAX / b) return false;
    *result = a * b;
    return true;
}

#define CSV_ALLOC_MAGIC 0xDEADBEEF
 static atomic_size_t g_total_allocated = SONICSV_ATOMIC_INIT(0);
 static atomic_size_t g_peak_allocated = SONICSV_ATOMIC_INIT(0);
 static atomic_size_t g_allocation_count = SONICSV_ATOMIC_INIT(0);
 
 // Thread-safe allocation tracking
 static sonicsv_always_inline void csv_track_allocation(csv_alloc_header_t* header) {
     size_t new_total = atomic_fetch_add_explicit(&g_total_allocated, header->size, memory_order_relaxed) + header->size;
     atomic_fetch_add_explicit(&g_allocation_count, 1, memory_order_relaxed);
 
     // Update peak if necessary (racy but approximate is fine)
     size_t current_peak = atomic_load_explicit(&g_peak_allocated, memory_order_relaxed);
     while (new_total > current_peak) {
         if (atomic_compare_exchange_weak_explicit(&g_peak_allocated, &current_peak, new_total,
                                                 memory_order_relaxed, memory_order_relaxed)) {
             break;
         }
     }
 }
 
 static sonicsv_always_inline void csv_untrack_allocation(csv_alloc_header_t* header) {
     if (header->magic == CSV_ALLOC_MAGIC) {
         atomic_fetch_sub_explicit(&g_total_allocated, header->size, memory_order_relaxed);
         atomic_fetch_sub_explicit(&g_allocation_count, 1, memory_order_relaxed);
     }
 }
 
 
 
// Try to get block from recycling pool
// NOTE: Pool recycling disabled due to size-class bug where blocks of different
// sizes within the same class could be reused, causing buffer overflows.
// See: https://github.com/anthropics/claude-code/issues/XXX
static sonicsv_always_inline void* csv_pool_alloc(size_t size, size_t alignment) {
    (void)size;
    (void)alignment;
    return NULL; // Disabled - always allocate fresh
}
 
// Return block to recycling pool
// NOTE: Pool recycling disabled - see csv_pool_alloc comment
static sonicsv_always_inline bool csv_pool_free(void* ptr, size_t size) {
    (void)ptr;
    (void)size;
    return false; // Disabled - always free to system
}
 
// Safe memory-aligned buffer allocation with tracking and recycling
// Uses a direct offset pointer for O(1) header lookup instead of magic number search
static sonicsv_always_inline void* csv_aligned_alloc(size_t size, size_t alignment) {
    if (size == 0) return NULL;
    if (alignment == 0) alignment = sizeof(void*);
    // Ensure alignment is power of 2 and at least pointer-sized
    if ((alignment & (alignment - 1)) != 0) return NULL;
    if (alignment < sizeof(void*)) alignment = sizeof(void*);

    // Prevent integer overflow with safe arithmetic
    if (size > SIZE_MAX - sizeof(csv_alloc_header_t) - alignment - sizeof(void*)) return NULL;

    // Include space for offset pointer before user data
    size_t total_size = sizeof(csv_alloc_header_t) + alignment + sizeof(void*) + size;
    void* raw_ptr = csv_pool_alloc(total_size, alignment);

    if (!raw_ptr) {
        raw_ptr = csv_sys_aligned_alloc(total_size, alignment);
        if (!raw_ptr) return NULL;
    }

    // Initialize header at the start
    csv_alloc_header_t* header = (csv_alloc_header_t*)raw_ptr;
    header->size = size;
    header->alignment = alignment;
    header->magic = CSV_ALLOC_MAGIC;
    header->next = NULL;
    header->prev = NULL;

    csv_track_allocation(header);

    // Calculate aligned user pointer (leave room for offset pointer)
    char* after_header = (char*)raw_ptr + sizeof(csv_alloc_header_t) + sizeof(void*);
    size_t misalignment = (uintptr_t)after_header % alignment;
    char* user_ptr = after_header;
    if (misalignment) {
        user_ptr += alignment - misalignment;
    }

    // Store pointer to header directly before user data (for O(1) lookup on free)
    void** header_ptr_slot = (void**)(user_ptr - sizeof(void*));
    *header_ptr_slot = header;

    // NOTE: user portion is intentionally NOT zero-initialized. Internal callers
    // either memset what they need or track usage via explicit size/pos counters,
    // so zeroing the full allocation here is wasted work (esp. on growth realloc
    // of large buffers like field_data_pool). Use csv_aligned_calloc when zeroed
    // memory is required.
    return user_ptr;
}

// Zero-initialized variant for callers that require it (e.g., hash-bucket arrays
// where empty entries are detected via NULL pointers).
static sonicsv_always_inline void* csv_aligned_calloc(size_t size, size_t alignment) {
    void* p = csv_aligned_alloc(size, alignment);
    if (p) memset(p, 0, size);
    return p;
}

static sonicsv_always_inline void csv_aligned_free(void* ptr) {
    if (!ptr) return;

    // Direct O(1) header lookup via stored pointer
    void** header_ptr_slot = (void**)((char*)ptr - sizeof(void*));
    csv_alloc_header_t* header = (csv_alloc_header_t*)*header_ptr_slot;

    // Validate header with bounds check
    if (header && (uintptr_t)header < (uintptr_t)ptr && header->magic == CSV_ALLOC_MAGIC) {
        csv_untrack_allocation(header);
        size_t original_size = header->size;
        header->magic = 0; // Clear magic to detect double-free

        // Try to recycle the block
        if (!csv_pool_free(header, original_size)) {
            csv_sys_aligned_free(header);
        }
    }
    // Silently ignore invalid pointers for safety
}
 
 // Memory statistics
 static sonicsv_always_inline size_t csv_get_allocated_memory(void) {
     return atomic_load_explicit(&g_total_allocated, memory_order_relaxed);
 }

 static sonicsv_always_inline size_t csv_get_peak_memory(void) {
     return atomic_load_explicit(&g_peak_allocated, memory_order_relaxed);
 }
 
 // Optimized buffer sizes based on typical CSV patterns
 #define CSV_INITIAL_FIELD_CAPACITY 512
 #define CSV_INITIAL_BUFFER_CAPACITY 16384
 #define CSV_FIELD_DATA_POOL_INITIAL 32768
 #define CSV_GROWTH_FACTOR 1.5  // Less aggressive growth to reduce memory waste

 // Below this size, mmap's fixed cost (open+fstat+mmap+madvise*2+munmap,
 // plus demand-paged minor faults as the parser scans the mapping) outweighs
 // its zero-copy benefit. csv_parse_file reads such files directly with read()
 // (using a stack buffer for <= 128 KB and a heap buffer up to 1 MB).
 #define CSV_MMAP_MIN_SIZE (1024 * 1024)
 #define CSV_STACK_READ_MAX (128 * 1024)
 
 // SIMD feature detection - single atomic with initialized flag in high bit
#define CSV_SIMD_INITIALIZED_FLAG 0x80000000U
static atomic_uint g_simd_features_atomic = SONICSV_ATOMIC_INIT(0);
 
 // Parser state machine
 typedef enum {
   CSV_STATE_FIELD_START,
   CSV_STATE_IN_QUOTED_FIELD,
   CSV_STATE_QUOTE_IN_QUOTED_FIELD,
 } csv_parse_state_t;
 
 // Internal parser structure - isolated and thread-safe.
 // NOTE: alignment of the *pointed-to* SIMD buffers is handled at allocation
 // time by csv_aligned_alloc. Keep struct alignment prefix for MSVC/C++ portability.
 struct sonicsv_aligned(64) csv_parser {
   csv_parse_options_t options;
   csv_row_callback_t row_callback;
   void *row_callback_data;
   csv_error_callback_t error_callback;
   void *error_callback_data;
   csv_parse_state_t state;
   char* unparsed_buffer;
   size_t unparsed_size;
   size_t unparsed_capacity;
   csv_field_t *fields;
   size_t fields_capacity;
   size_t num_fields;
   char *field_buffer;
   size_t field_buffer_capacity;
   size_t field_buffer_pos;
   // Optimized field data storage with better memory layout
   char *field_data_pool;
   size_t field_data_pool_size;
   size_t field_data_pool_capacity;
   csv_stats_t stats;
   struct timespec start_time;
   size_t peak_memory;
   uint64_t current_row_start_offset;
   // Incremental running totals (avoid per-field/per-row FP divisions in hot path).
   // Averages are derived in csv_parser_get_stats from these counters.
   uint64_t sum_field_size;
   uint64_t sum_row_size;
   size_t current_row_size; // total bytes of fields in row being assembled
   uint32_t simd_features;
   // Set when a chunk consumed a `\r` as a row terminator without seeing the
   // following byte. If the next chunk starts with `\n`, it's the second half
   // of a CRLF and must be skipped — without this flag the parser would emit
   // an empty row for the lone `\n`.
   bool pending_lf_skip;
   // UTF-8 BOM detection at the start of input, which may be split across
   // calls: bom_done once decided, bom_matched = BOM bytes held back so far.
   bool bom_done;
   uint8_t bom_matched;
   // Bytes at the start of unparsed_buffer already searched without finding
   // the end of the pending field, so the next call resumes the search there
   // instead of rescanning (which made long fields quadratic when streamed).
   size_t scan_resume;
   // Set while the parallel driver runs this parser's own sequential parse
   // (fallback), so csv_parse_buffer doesn't dispatch to it again.
   bool in_parallel;
   // Parser instance ID for debugging
   uint64_t instance_id;
 };
 
 // Thread-safe instance ID generation
 static sonicsv_atomic_u64_t g_next_parser_id = SONICSV_ATOMIC_INIT(1);
 
 // --- Enhanced Runtime SIMD Feature Detection ---
 #if !defined(SONICSV_DISABLE_SIMD) && (defined(__x86_64__) || defined(_M_X64))
 #if defined(__GNUC__) || defined(__clang__)
 static sonicsv_cold uint64_t csv_xgetbv0(void) {
     uint32_t eax, edx;
     __asm__ volatile("xgetbv" : "=a"(eax), "=d"(edx) : "c"(0));
     return ((uint64_t)edx << 32) | eax;
 }
 #endif

 static sonicsv_cold uint32_t csv_detect_x86_features(void) {
     uint32_t features = CSV_SIMD_NONE;

 #if defined(__GNUC__) || defined(__clang__)
     unsigned int eax, ebx, ecx, edx;

     // Check if CPUID is supported
     if (__get_cpuid_max(0, NULL) == 0) return features;

     bool has_popcnt = false;
     bool os_avx = false;
     bool os_avx512 = false;

     // Leaf 1 ECX bits (Intel SDM):
     //   bit  1 = PCLMULQDQ, bit 20 = SSE4.2, bit 23 = POPCNT,
     //   bit 27 = OSXSAVE,   bit 28 = AVX
     if (__get_cpuid(1, &eax, &ebx, &ecx, &edx)) {
         has_popcnt = (ecx & (1u << 23)) != 0;
         if ((ecx & (1u << 20)) && has_popcnt) {
             features |= CSV_SIMD_SSE4_2;
         }
         if (ecx & (1u << 1)) {
             features |= CSV_SIMD_PCLMUL;
         }
         if ((ecx & (1u << 28)) && (ecx & (1u << 27))) {
             uint64_t xcr0 = csv_xgetbv0();
             os_avx = (xcr0 & 0x6) == 0x6;
             os_avx512 = (xcr0 & 0xE6) == 0xE6;
             if (os_avx && has_popcnt) {
                 features |= CSV_SIMD_AVX;
             }
         }
     }

     // Leaf 7 subleaf 0 EBX bits (Intel SDM):
     //   bit  3 = BMI1, bit 5 = AVX2, bit 16 = AVX-512F, bit 30 = AVX-512BW
     if (__get_cpuid_max(0, NULL) >= 7) {
         if (__get_cpuid_count(7, 0, &eax, &ebx, &ecx, &edx)) {
             const bool has_bmi1 = (ebx & (1u << 3)) != 0;
             if (os_avx && has_popcnt && has_bmi1 && (ebx & (1u << 5))) {
                 features |= CSV_SIMD_AVX2;
             }
             if (os_avx512 && has_popcnt && has_bmi1 &&
                 (ebx & (1u << 16)) && (ebx & (1u << 30))) {
                 features |= CSV_SIMD_AVX512;
             }
         }
     }
 #elif defined(_MSC_VER)
#  if !defined(HAVE_SSE4_2)
     return features;
#  else
     int info[4];
     __cpuid(info, 0);
     int max_leaf = info[0];
     if (max_leaf < 1) return features;

     bool has_popcnt = false;
     bool os_avx = false;
     bool os_avx512 = false;

     __cpuid(info, 1);
     has_popcnt = (info[2] & (1 << 23)) != 0;
     if ((info[2] & (1 << 20)) && has_popcnt) features |= CSV_SIMD_SSE4_2;
     if (info[2] & (1 << 1)) features |= CSV_SIMD_PCLMUL;
     if ((info[2] & (1 << 28)) && (info[2] & (1 << 27))) {
         unsigned long long xcr0 = _xgetbv(0);
         os_avx = (xcr0 & 0x6) == 0x6;
         os_avx512 = (xcr0 & 0xE6) == 0xE6;
#    ifdef HAVE_AVX
         if (os_avx && has_popcnt) features |= CSV_SIMD_AVX;
#    endif
     }

     if (max_leaf >= 7) {
         __cpuidex(info, 7, 0);
         const bool has_bmi1 = (info[1] & (1 << 3)) != 0;
#    ifdef HAVE_AVX2
         if (os_avx && has_popcnt && has_bmi1 && (info[1] & (1 << 5))) features |= CSV_SIMD_AVX2;
#    endif
#    ifdef HAVE_AVX512
         if (os_avx512 && has_popcnt && has_bmi1 &&
             (info[1] & (1 << 16)) && (info[1] & (1 << 30)))
             features |= CSV_SIMD_AVX512;
#    endif
     }
#  endif
 #endif
     return features;
 }
 #endif
 
 #if defined(__aarch64__) || defined(_M_ARM64)
 static sonicsv_cold uint32_t csv_detect_arm_features(void) {
     uint32_t features = CSV_SIMD_NONE;
 
 #ifdef HAVE_NEON
     // NEON is mandatory on ARMv8-A (AArch64)
     features |= CSV_SIMD_NEON;
 #endif
 
 #ifdef HAVE_SVE
 #  if defined(__linux__) && defined(AT_HWCAP) && defined(HWCAP_SVE)
     if (getauxval(AT_HWCAP) & HWCAP_SVE) features |= CSV_SIMD_SVE;
 #  else
     features |= CSV_SIMD_SVE;
 #  endif
 #endif
 
     return features;
 }
 #endif
 
static sonicsv_cold uint32_t csv_simd_init(void) {
    uint32_t features = CSV_SIMD_NONE;

#if !defined(SONICSV_DISABLE_SIMD) && (defined(__x86_64__) || defined(_M_X64))
    features = csv_detect_x86_features();
#elif defined(__aarch64__) || defined(_M_ARM64)
    features = csv_detect_arm_features();
#endif

    features |= CSV_SIMD_INITIALIZED_FLAG;
    atomic_store_explicit(&g_simd_features_atomic, features, memory_order_relaxed);
    return features;
}
 
// --- Search result struct ---
typedef struct { const char *pos; size_t offset; } csv_search_result_t;

static sonicsv_always_inline csv_search_result_t csv_make_search_result(const char *pos, size_t offset) {
    csv_search_result_t r;
    r.pos = pos;
    r.offset = offset;
    return r;
}

// SWAR helper macros for processing 8 bytes at a time
#define SWAR_BROADCAST(c) (0x0101010101010101ULL * (uint8_t)(c))
#define SWAR_HAS_ZERO(x) (((x) - 0x0101010101010101ULL) & ~(x) & 0x8080808080808080ULL)

// Find position of first matching byte in 64-bit word
static sonicsv_force_inline int csv_swar_find_first(uint64_t mask) {
#if SONICSV_LITTLE_ENDIAN
    return sonicsv_ctz64(mask) >> 3;
#else
    return sonicsv_clz64(mask) >> 3;
#endif
}

// --- Optimized SIMD implementations ---
// SWAR-optimized scalar fallback processes 8 bytes at a time
static sonicsv_force_inline csv_search_result_t csv_scalar_find_char(const char *d, size_t s, char c1, char c2, char c3, char c4) {
    if (sonicsv_unlikely(s == 0)) return csv_make_search_result(NULL, 0);

    // Handle unaligned prefix
    size_t i = 0;
    size_t align_offset = (uintptr_t)d & 7;
    if (align_offset != 0) {
        size_t prefix_len = 8 - align_offset;
        if (prefix_len > s) prefix_len = s;
        for (; i < prefix_len; i++) {
            char c = d[i];
            if (c == c1 || c == c2 || c == c3 || c == c4)
                return csv_make_search_result(d + i, i);
        }
    }

    // SWAR main loop - process 8 bytes at a time
    if (s >= 8) {
        uint64_t bc1 = SWAR_BROADCAST(c1);
        uint64_t bc2 = SWAR_BROADCAST(c2);
        uint64_t bc3 = SWAR_BROADCAST(c3);
        uint64_t bc4 = SWAR_BROADCAST(c4);

        for (; i + 8 <= s; i += 8) {
            uint64_t chunk;
            memcpy(&chunk, d + i, 8);

            // XOR with broadcast values - matching bytes become 0
            uint64_t m1 = SWAR_HAS_ZERO(chunk ^ bc1);
            uint64_t m2 = SWAR_HAS_ZERO(chunk ^ bc2);
            uint64_t m3 = SWAR_HAS_ZERO(chunk ^ bc3);
            uint64_t m4 = SWAR_HAS_ZERO(chunk ^ bc4);
            uint64_t combined = m1 | m2 | m3 | m4;

            if (combined) {
                int pos = csv_swar_find_first(combined);
                return csv_make_search_result(d + i + pos, i + pos);
            }
        }
    }

    // Handle remaining bytes
    for (; i < s; i++) {
        char c = d[i];
        if (c == c1 || c == c2 || c == c3 || c == c4)
            return csv_make_search_result(d + i, i);
    }

    return csv_make_search_result(NULL, s);
}

#ifdef HAVE_AVX512
SONICSV_TARGET("avx512f,avx512bw,bmi")
static sonicsv_hot const char* csv_avx512_find_single_char(const char *d, size_t s, char target) {
    if (sonicsv_unlikely(!d || s < 64)) return NULL;

    const __m512i needle = _mm512_set1_epi8(target);
    size_t i = 0;
    for (; i + 128 <= s; i += 128) {
        const __mmask64 m0 = _mm512_cmpeq_epi8_mask(_mm512_loadu_si512((const void*)(d + i)), needle);
        const __mmask64 m1 = _mm512_cmpeq_epi8_mask(_mm512_loadu_si512((const void*)(d + i + 64)), needle);
        if (m0 | m1) {
            if (m0) return d + i + sonicsv_ctz64((uint64_t)m0);
            return d + i + 64 + sonicsv_ctz64((uint64_t)m1);
        }
    }
    for (; i + 64 <= s; i += 64) {
        __mmask64 mask = _mm512_cmpeq_epi8_mask(_mm512_loadu_si512((const void*)(d + i)), needle);
        if (mask) return d + i + sonicsv_ctz64((uint64_t)mask);
    }

    return NULL;
}
#endif

#ifdef HAVE_AVX2
SONICSV_TARGET("avx2,bmi")
static sonicsv_hot const char* csv_avx2_find_single_char(const char *d, size_t s, char target) {
    if (sonicsv_unlikely(!d || s < 32)) return NULL;

    const __m256i needle = _mm256_set1_epi8(target);
    size_t i = 0;
    for (; i + 64 <= s; i += 64) {
        const __m256i c0 = _mm256_cmpeq_epi8(_mm256_loadu_si256((const __m256i*)(d + i)), needle);
        const __m256i c1 = _mm256_cmpeq_epi8(_mm256_loadu_si256((const __m256i*)(d + i + 32)), needle);
        if (_mm256_movemask_epi8(_mm256_or_si256(c0, c1))) {
            uint32_t m0 = (uint32_t)_mm256_movemask_epi8(c0);
            if (m0) return d + i + sonicsv_ctz32(m0);
            uint32_t m1 = (uint32_t)_mm256_movemask_epi8(c1);
            return d + i + 32 + sonicsv_ctz32(m1);
        }
    }
    for (; i + 32 <= s; i += 32) {
        __m256i chunk = _mm256_loadu_si256((const __m256i*)(d + i));
        uint32_t mask = (uint32_t)_mm256_movemask_epi8(_mm256_cmpeq_epi8(chunk, needle));
        if (mask) return d + i + sonicsv_ctz32(mask);
    }

    return NULL;
}
#endif

#ifdef HAVE_AVX
SONICSV_TARGET("avx")
static sonicsv_hot const char* csv_avx_find_single_char(const char *d, size_t s, char target) {
    if (sonicsv_unlikely(!d || s < 16)) return NULL;

    const __m128i needle = _mm_set1_epi8(target);
    size_t i = 0;
    for (; i + 32 <= s; i += 32) {
        const __m128i c0 = _mm_cmpeq_epi8(_mm_loadu_si128((const __m128i*)(d + i)), needle);
        const __m128i c1 = _mm_cmpeq_epi8(_mm_loadu_si128((const __m128i*)(d + i + 16)), needle);
        if (_mm_movemask_epi8(_mm_or_si128(c0, c1))) {
            uint32_t m0 = (uint32_t)_mm_movemask_epi8(c0);
            if (m0) return d + i + sonicsv_ctz32(m0);
            uint32_t m1 = (uint32_t)_mm_movemask_epi8(c1);
            return d + i + 16 + sonicsv_ctz32(m1);
        }
    }
    for (; i + 16 <= s; i += 16) {
        __m128i chunk = _mm_loadu_si128((const __m128i*)(d + i));
        uint32_t mask = (uint32_t)_mm_movemask_epi8(_mm_cmpeq_epi8(chunk, needle));
        if (mask) return d + i + sonicsv_ctz32(mask);
    }

    return NULL;
}
#endif

#ifdef HAVE_SSE4_2
SONICSV_TARGET("sse4.2")
static sonicsv_hot const char* csv_sse42_find_single_char(const char *d, size_t s, char target) {
    if (sonicsv_unlikely(!d || s < 16)) return NULL;

    const __m128i needle = _mm_set1_epi8(target);
    size_t i = 0;
    for (; i + 32 <= s; i += 32) {
        const __m128i c0 = _mm_cmpeq_epi8(_mm_loadu_si128((const __m128i*)(d + i)), needle);
        const __m128i c1 = _mm_cmpeq_epi8(_mm_loadu_si128((const __m128i*)(d + i + 16)), needle);
        if (_mm_movemask_epi8(_mm_or_si128(c0, c1))) {
            uint32_t m0 = (uint32_t)_mm_movemask_epi8(c0);
            if (m0) return d + i + sonicsv_ctz32(m0);
            uint32_t m1 = (uint32_t)_mm_movemask_epi8(c1);
            return d + i + 16 + sonicsv_ctz32(m1);
        }
    }
    for (; i + 16 <= s; i += 16) {
        __m128i chunk = _mm_loadu_si128((const __m128i*)(d + i));
        uint32_t mask = (uint32_t)_mm_movemask_epi8(_mm_cmpeq_epi8(chunk, needle));
        if (mask) return d + i + sonicsv_ctz32(mask);
    }

    return NULL;
}
#endif

// Optimized single-character search. Uses NEON / AVX-512 / AVX2 / AVX / SSE4.2
// when available and SWAR for portable tails.
static sonicsv_always_inline const char* csv_find_single_char(const char *d, size_t s, char target) {
    if (sonicsv_unlikely(s == 0)) return NULL;

    size_t i = 0;

#if defined(__x86_64__) || defined(_M_X64)
    uint32_t features = csv_get_simd_features();
    (void)features;
#ifdef HAVE_AVX512
    if (sonicsv_likely(features & CSV_SIMD_AVX512)) {
        const char *found = csv_avx512_find_single_char(d, s, target);
        if (found) return found;
        i = s & ~(size_t)63;
    } else
#endif
#ifdef HAVE_AVX2
    if (sonicsv_likely(features & CSV_SIMD_AVX2)) {
        const char *found = csv_avx2_find_single_char(d, s, target);
        if (found) return found;
        i = s & ~(size_t)31;
    } else
#endif
#ifdef HAVE_AVX
    if (sonicsv_likely(features & CSV_SIMD_AVX)) {
        const char *found = csv_avx_find_single_char(d, s, target);
        if (found) return found;
        i = s & ~(size_t)15;
    } else
#endif
#ifdef HAVE_SSE4_2
    if (sonicsv_likely(features & CSV_SIMD_SSE4_2)) {
        const char *found = csv_sse42_find_single_char(d, s, target);
        if (found) return found;
        i = s & ~(size_t)15;
    }
#endif
#endif

#if defined(HAVE_NEON)
    if (s >= 16) {
        const uint8x16_t v = vdupq_n_u8((uint8_t)target);
        // 64-byte fast skip for long quoted fields, then 32/16-byte tail.
        for (; i + 64 <= s; i += 64) {
            const uint8_t *p = (const uint8_t *)(d + i);
            const uint8x16_t cmp0 = vceqq_u8(vld1q_u8(p), v);
            const uint8x16_t cmp1 = vceqq_u8(vld1q_u8(p + 16), v);
            const uint8x16_t cmp2 = vceqq_u8(vld1q_u8(p + 32), v);
            const uint8x16_t cmp3 = vceqq_u8(vld1q_u8(p + 48), v);
            const uint8x16_t any = vorrq_u8(vorrq_u8(cmp0, cmp1), vorrq_u8(cmp2, cmp3));
            if (vmaxvq_u32(vreinterpretq_u32_u8(any)) != 0) {
                uint64_t m0 = vget_lane_u64(vreinterpret_u64_u8(vshrn_n_u16(vreinterpretq_u16_u8(cmp0), 4)), 0);
#if SONICSV_BIG_ENDIAN
                m0 = csv_bswap64(m0);
#endif
                if (m0) return d + i + (sonicsv_ctz64(m0) >> 2);
                uint64_t m1 = vget_lane_u64(vreinterpret_u64_u8(vshrn_n_u16(vreinterpretq_u16_u8(cmp1), 4)), 0);
#if SONICSV_BIG_ENDIAN
                m1 = csv_bswap64(m1);
#endif
                if (m1) return d + i + 16 + (sonicsv_ctz64(m1) >> 2);
                uint64_t m2 = vget_lane_u64(vreinterpret_u64_u8(vshrn_n_u16(vreinterpretq_u16_u8(cmp2), 4)), 0);
#if SONICSV_BIG_ENDIAN
                m2 = csv_bswap64(m2);
#endif
                if (m2) return d + i + 32 + (sonicsv_ctz64(m2) >> 2);
                uint64_t m3 = vget_lane_u64(vreinterpret_u64_u8(vshrn_n_u16(vreinterpretq_u16_u8(cmp3), 4)), 0);
#if SONICSV_BIG_ENDIAN
                m3 = csv_bswap64(m3);
#endif
                return d + i + 48 + (sonicsv_ctz64(m3) >> 2);
            }
        }
        for (; i + 16 <= s; i += 16) {
            uint8x16_t chunk = vld1q_u8((const uint8_t*)(d + i));
            uint8x16_t cmp = vceqq_u8(chunk, v);
            // shrn-by-4 movemask: byte k -> nibble k, ctz>>2 = first match index.
            uint64_t mask = vget_lane_u64(
                vreinterpret_u64_u8(vshrn_n_u16(vreinterpretq_u16_u8(cmp), 4)), 0);
#if SONICSV_BIG_ENDIAN
            mask = csv_bswap64(mask);
#endif
            if (mask) return d + i + (sonicsv_ctz64(mask) >> 2);
        }
    }
#endif

    // SWAR main loop for single char - process 8 bytes at a time
    if (s - i >= 8) {
        uint64_t broadcast = SWAR_BROADCAST(target);

        for (; i + 8 <= s; i += 8) {
            uint64_t chunk;
            memcpy(&chunk, d + i, 8);

            uint64_t match = SWAR_HAS_ZERO(chunk ^ broadcast);
            if (match) {
                int pos = csv_swar_find_first(match);
                return d + i + pos;
            }
        }
    }

    // Handle remaining bytes
    for (; i < s; i++) {
        if (d[i] == target) return d + i;
    }

    return NULL;
}

#ifdef HAVE_AVX512
 SONICSV_TARGET("avx512f,avx512bw,bmi")
 static sonicsv_hot csv_search_result_t csv_avx512_find_char(const char *d, size_t s, char c1, char c2, char c3, char c4) {
   if (sonicsv_unlikely(s < 64)) return csv_scalar_find_char(d, s, c1, c2, c3, c4);
   if (sonicsv_unlikely(!d || s == 0)) return csv_make_search_result(NULL, s);

   __m512i v_c1 = _mm512_set1_epi8(c1), v_c2 = _mm512_set1_epi8(c2),
           v_c3 = _mm512_set1_epi8(c3), v_c4 = _mm512_set1_epi8(c4);
   size_t i = 0;

   for (; i + 64 <= s; i += 64) {
     __m512i chunk = _mm512_loadu_si512((const void*)(d + i));
     __mmask64 mask = _mm512_cmpeq_epi8_mask(chunk, v_c1) |
                      _mm512_cmpeq_epi8_mask(chunk, v_c2) |
                      _mm512_cmpeq_epi8_mask(chunk, v_c3) |
                      _mm512_cmpeq_epi8_mask(chunk, v_c4);
     if (mask) {
       size_t bit_pos = sonicsv_ctz64((uint64_t)mask);
       return csv_make_search_result(d + i + bit_pos, i + bit_pos);
     }
   }

   if (i < s) {
     csv_search_result_t tail = csv_scalar_find_char(d + i, s - i, c1, c2, c3, c4);
     if (tail.pos) tail.offset += i;
     else tail.offset = s;
     return tail;
   }

   return csv_make_search_result(NULL, s);
 }
#endif

#ifdef HAVE_AVX
 SONICSV_TARGET("avx")
 static sonicsv_hot csv_search_result_t csv_avx_find_char(const char *d, size_t s, char c1, char c2, char c3, char c4) {
   if (sonicsv_unlikely(s < 16)) return csv_scalar_find_char(d, s, c1, c2, c3, c4);
   if (sonicsv_unlikely(!d || s == 0)) return csv_make_search_result(NULL, s);

   __m128i v_c1 = _mm_set1_epi8(c1), v_c2 = _mm_set1_epi8(c2),
           v_c3 = _mm_set1_epi8(c3), v_c4 = _mm_set1_epi8(c4);
   size_t i = 0;

   for (; i + 16 <= s; i += 16) {
     __m128i chunk = _mm_loadu_si128((__m128i const*)(d + i));
     __m128i cmp = _mm_or_si128(_mm_or_si128(
       _mm_or_si128(_mm_cmpeq_epi8(chunk, v_c1), _mm_cmpeq_epi8(chunk, v_c2)),
       _mm_cmpeq_epi8(chunk, v_c3)), _mm_cmpeq_epi8(chunk, v_c4));
     uint32_t mask = (uint32_t)_mm_movemask_epi8(cmp);
     if (mask != 0) {
       size_t bit_pos = sonicsv_ctz32(mask);
       if (i + bit_pos < s) return csv_make_search_result(d + i + bit_pos, i + bit_pos);
     }
   }

   if (i < s) {
     csv_search_result_t tail = csv_scalar_find_char(d + i, s - i, c1, c2, c3, c4);
     if (tail.pos) tail.offset += i;
     else tail.offset = s;
     return tail;
   }

   return csv_make_search_result(NULL, s);
 }
#endif

#ifdef HAVE_SSE4_2
 SONICSV_TARGET("sse4.2")
 static sonicsv_hot csv_search_result_t csv_sse42_find_char(const char *d, size_t s, char c1, char c2, char c3, char c4) {
   if (sonicsv_unlikely(s < 16)) return csv_scalar_find_char(d, s, c1, c2, c3, c4);
 
   // Bounds check to prevent buffer overrun
   if (sonicsv_unlikely(!d || s == 0)) return csv_make_search_result(NULL, s);
 
   __m128i v_c1 = _mm_set1_epi8(c1), v_c2 = _mm_set1_epi8(c2),
           v_c3 = _mm_set1_epi8(c3), v_c4 = _mm_set1_epi8(c4);
   size_t i = 0;
 
   // Safe loop with explicit bounds checking
   for (; i + 16 <= s && i <= s - 16; i += 16) {
     __m128i chunk = _mm_loadu_si128((__m128i const*)(d + i));
     __m128i cmp = _mm_or_si128(_mm_or_si128(
       _mm_or_si128(_mm_cmpeq_epi8(chunk, v_c1), _mm_cmpeq_epi8(chunk, v_c2)),
       _mm_cmpeq_epi8(chunk, v_c3)), _mm_cmpeq_epi8(chunk, v_c4));
     uint32_t mask = _mm_movemask_epi8(cmp);
     if (mask != 0) {
       size_t bit_pos = sonicsv_ctz32(mask);
       if (i + bit_pos < s) return csv_make_search_result(d + i + bit_pos, i + bit_pos);
     }
   }
 
   // Safe tail processing
   if (i < s) {
     csv_search_result_t tail = csv_scalar_find_char(d + i, s - i, c1, c2, c3, c4);
     if (tail.pos) tail.offset += i;
     else tail.offset = s;
     return tail;
   }
 
   return csv_make_search_result(NULL, s);
 }
 #endif
 
 #ifdef HAVE_AVX2
 SONICSV_TARGET("avx2,bmi")
 static sonicsv_hot csv_search_result_t csv_avx2_find_char(const char *d, size_t s, char c1, char c2, char c3, char c4) {
   if (sonicsv_unlikely(s < 32)) return csv_scalar_find_char(d, s, c1, c2, c3, c4);
 
   // Bounds check to prevent buffer overrun
   if (sonicsv_unlikely(!d || s == 0)) return csv_make_search_result(NULL, s);
 
   __m256i v_c1 = _mm256_set1_epi8(c1), v_c2 = _mm256_set1_epi8(c2),
           v_c3 = _mm256_set1_epi8(c3), v_c4 = _mm256_set1_epi8(c4);
   size_t i = 0;
 
   // Safe loop with explicit bounds checking
   for (; i + 32 <= s && i <= s - 32; i += 32) {
     // Safe prefetch - only if we have enough remaining data
     if (i + 64 <= s) sonicsv_prefetch_read(d, i + 64);
     __m256i chunk = _mm256_loadu_si256((__m256i const*)(d + i));
     uint32_t mask = _mm256_movemask_epi8(_mm256_or_si256(_mm256_or_si256(
       _mm256_or_si256(_mm256_cmpeq_epi8(chunk, v_c1), _mm256_cmpeq_epi8(chunk, v_c2)),
       _mm256_cmpeq_epi8(chunk, v_c3)), _mm256_cmpeq_epi8(chunk, v_c4)));
     if (mask != 0) {
       size_t bit_pos = sonicsv_ctz32(mask);
       if (i + bit_pos < s) return csv_make_search_result(d + i + bit_pos, i + bit_pos);
     }
   }
 
   // Safe tail processing
   if (i < s) {
     csv_search_result_t tail = csv_scalar_find_char(d + i, s - i, c1, c2, c3, c4);
     if (tail.pos) tail.offset += i;
     else tail.offset = s;
     return tail;
   }
 
   return csv_make_search_result(NULL, s);
 }
 #endif
 
 #ifdef HAVE_NEON
 static sonicsv_hot csv_search_result_t csv_neon_find_char(const char *d, size_t s, char c1, char c2, char c3, char c4) {
   if (sonicsv_unlikely(s < 16)) return csv_scalar_find_char(d, s, c1, c2, c3, c4);
 
   // Bounds check to prevent buffer overrun
   if (sonicsv_unlikely(!d || s == 0)) return csv_make_search_result(NULL, s);
 
   uint8x16_t v_c1 = vdupq_n_u8((uint8_t)c1), v_c2 = vdupq_n_u8((uint8_t)c2),
              v_c3 = vdupq_n_u8((uint8_t)c3), v_c4 = vdupq_n_u8((uint8_t)c4);
   size_t i = 0;
 
   // Safe loop with explicit bounds checking
   for (; i + 16 <= s && i <= s - 16; i += 16) {
     // Safe prefetch - only if we have enough remaining data
     if (i + 64 <= s) sonicsv_prefetch_read(d, i + 64);
     uint8x16_t chunk = vld1q_u8((uint8_t const*)(d + i));
     uint8x16_t cmp = vorrq_u8(vorrq_u8(
       vorrq_u8(vceqq_u8(chunk, v_c1), vceqq_u8(chunk, v_c2)),
       vceqq_u8(chunk, v_c3)), vceqq_u8(chunk, v_c4));
 
     // shrn-by-4 movemask: 4 bits per byte, ctz>>2 = first match index.
     uint64_t mask = vget_lane_u64(
         vreinterpret_u64_u8(vshrn_n_u16(vreinterpretq_u16_u8(cmp), 4)), 0);
 #if SONICSV_BIG_ENDIAN
     mask = csv_bswap64(mask);
 #endif
     if (mask != 0) {
       int pos = sonicsv_ctz64(mask) >> 2;
       if (i + pos < s) return csv_make_search_result(d + i + pos, i + pos);
     }
   }
 
   // Safe tail processing
   if (i < s) {
     csv_search_result_t tail = csv_scalar_find_char(d + i, s - i, c1, c2, c3, c4);
     if (tail.pos) tail.offset += i;
     else tail.offset = s;
     return tail;
   }
 
   return csv_make_search_result(NULL, s);
 }
 #endif

// Parser-isolated SIMD interface. The per-iteration prefetch inside each SIMD
// loop already covers ahead-of-stream lines; an upfront 32-line prefetch burst
// here is redundant and just pollutes the cache for short scans.
static sonicsv_always_inline csv_search_result_t csv_find_special_char_with_parser(csv_parser_t *parser, const char *d, size_t s, char del, char quo, char nl, char cr) {
    uint32_t features = parser ? parser->simd_features : csv_get_simd_features();
    (void)features;
 
     // Dispatch to best available implementation
 #if defined(__x86_64__) || defined(_M_X64)
     #ifdef HAVE_AVX512
     if (sonicsv_likely(features & CSV_SIMD_AVX512)) {
         if (parser) parser->stats.perf.simd_ops++;
         return csv_avx512_find_char(d, s, del, quo, nl, cr);
     }
     #endif
     #ifdef HAVE_AVX2
     if (sonicsv_likely(features & CSV_SIMD_AVX2)) {
         if (parser) parser->stats.perf.simd_ops++;
         return csv_avx2_find_char(d, s, del, quo, nl, cr);
     }
     #endif
     #ifdef HAVE_AVX
     if (sonicsv_likely(features & CSV_SIMD_AVX)) {
         if (parser) parser->stats.perf.simd_ops++;
         return csv_avx_find_char(d, s, del, quo, nl, cr);
     }
     #endif
     #ifdef HAVE_SSE4_2
     if (sonicsv_likely(features & CSV_SIMD_SSE4_2)) {
         if (parser) parser->stats.perf.simd_ops++;
         return csv_sse42_find_char(d, s, del, quo, nl, cr);
     }
     #endif
 #elif defined(__aarch64__) || defined(_M_ARM64)
     #ifdef HAVE_NEON
     if (sonicsv_likely(features & CSV_SIMD_NEON)) {
         if (parser) parser->stats.perf.simd_ops++;
         return csv_neon_find_char(d, s, del, quo, nl, cr);
     }
     #endif
 #endif
 
     // Fallback to scalar implementation
     if (parser) parser->stats.perf.scalar_fallbacks++;
     return csv_scalar_find_char(d, s, del, quo, nl, cr);
 }
 
 // Backward compatibility wrapper (no parser context)
static sonicsv_always_inline csv_search_result_t csv_find_special_char(const char *d, size_t s, char del, char quo, char nl, char cr) {
    uint32_t features = csv_get_simd_features();
    (void)features;

#if defined(__x86_64__) || defined(_M_X64)
    #ifdef HAVE_AVX512
    if (sonicsv_likely(features & CSV_SIMD_AVX512))
        return csv_avx512_find_char(d, s, del, quo, nl, cr);
    #endif
    #ifdef HAVE_AVX2
    if (sonicsv_likely(features & CSV_SIMD_AVX2))
        return csv_avx2_find_char(d, s, del, quo, nl, cr);
    #endif
    #ifdef HAVE_AVX
    if (sonicsv_likely(features & CSV_SIMD_AVX))
        return csv_avx_find_char(d, s, del, quo, nl, cr);
    #endif
    #ifdef HAVE_SSE4_2
    if (sonicsv_likely(features & CSV_SIMD_SSE4_2))
        return csv_sse42_find_char(d, s, del, quo, nl, cr);
    #endif
#elif defined(__aarch64__) || defined(_M_ARM64)
    #ifdef HAVE_NEON
    if (sonicsv_likely(features & CSV_SIMD_NEON))
        return csv_neon_find_char(d, s, del, quo, nl, cr);
    #endif
#endif

    return csv_scalar_find_char(d, s, del, quo, nl, cr);
}
 
// Bytes held by a parser's growable buffers (what max_memory_kb limits).
static sonicsv_always_inline size_t csv_parser_buffer_bytes(const csv_parser_t *p) {
    return p->fields_capacity * sizeof(csv_field_t) + p->field_buffer_capacity +
           p->unparsed_capacity + p->field_data_pool_capacity;
}

// --- Enhanced helper functions ---
// Enhanced memory allocation with overflow protection and growth strategy
static sonicsv_force_inline csv_error_t ensure_capacity_safe(void **p, size_t *cap, size_t req, size_t el_sz, csv_parser_t *parser) {
    if (sonicsv_likely(*cap >= req)) return CSV_OK;

    // Validate inputs
    if (el_sz == 0) return CSV_ERROR_INVALID_ARGS;

    // Check for integer overflow using safe multiplication
    size_t req_size;
    if (!csv_safe_mul(req, el_sz, &req_size)) return CSV_ERROR_OUT_OF_MEMORY;

    // Calculate new capacity with growth factor
    size_t new_cap = *cap ? (size_t)(*cap * CSV_GROWTH_FACTOR) + 1 : 64;
    if (new_cap < req) new_cap = req;

    // Align to cache line boundaries for better performance
    new_cap = (new_cap + SONICSV_CACHE_LINE_SIZE - 1) & ~((size_t)(SONICSV_CACHE_LINE_SIZE - 1));

    // Safe multiplication for new size
    size_t new_size;
    if (!csv_safe_mul(new_cap, el_sz, &new_size)) return CSV_ERROR_OUT_OF_MEMORY;

    // Enforce max_memory_kb against this parser's own buffers (not the
    // process-wide allocation counter, which other parsers and threads share).
    if (parser && parser->options.max_memory_kb > 0) {
        size_t current_memory = csv_parser_buffer_bytes(parser);
        size_t old_size = *cap * el_sz;
        size_t max_allowed = parser->options.max_memory_kb > SIZE_MAX / 1024
                             ? SIZE_MAX : parser->options.max_memory_kb * 1024;
        size_t others = current_memory > old_size ? current_memory - old_size : 0;
        if (new_size > max_allowed || others > max_allowed - new_size) {
            return CSV_ERROR_OUT_OF_MEMORY;
        }
    }

    void *new_p = csv_aligned_alloc(new_size, SONICSV_SIMD_ALIGN);
    if (sonicsv_unlikely(!new_p)) return CSV_ERROR_OUT_OF_MEMORY;

    if (*p) {
        size_t copy_size = *cap * el_sz;
        memcpy(new_p, *p, copy_size);
        csv_aligned_free(*p);
     }
 
     *p = new_p;
     *cap = new_cap;
 
     // Update parser memory tracking
     if (parser) {
         parser->peak_memory = csv_get_peak_memory();
     }
 
     return CSV_OK;
 }
 
 static sonicsv_always_inline csv_error_t ensure_capacity(void **p, size_t *cap, size_t req, size_t el_sz, csv_parser_t *parser) {
     return ensure_capacity_safe(p, cap, req, el_sz, parser);
 }

// ----------------------------------------------------------------------------
// Field-pointer stabilization for chunked-feed correctness.
//
// The slow path emits unquoted fields zero-copy: the field's `data` pointer
// references the source buffer (the user's chunk or the parser-owned
// `unparsed_buffer`). When parsing in chunks (is_final=false), the parser
// retains the chunk's data inside `unparsed_buffer` so a partial row can
// resume on the next call. Two operations would invalidate previously-
// emitted field pointers if left unhandled:
//
//   1. ensure_capacity reallocating `unparsed_buffer` to a larger backing
//      allocation — the buffer moves and old pointers point at freed memory.
//   2. memmove compacting `unparsed_buffer` at end of a partial-save —
//      the bytes a field pointer references get overwritten by the shift.
//
// `csv_relocate_field_pointers` handles case 1: after a known relocation,
// it adjusts every field pointer that referenced the old buffer to the
// equivalent offset in the new buffer.
//
// `csv_stabilize_pending_fields` handles case 2: it copies the data of any
// pending field whose `data` lies in the about-to-be-mutated buffer into
// `field_data_pool` (which won't be reused or compacted during this parse),
// then re-points the field at the pool. This must happen BEFORE the memmove.

static sonicsv_force_inline void csv_relocate_field_pointers(
    csv_parser_t *p, const char *old_buf, size_t old_cap, const char *new_buf) {
    if (old_buf == new_buf || p->num_fields == 0 || !old_buf) return;
    const char *old_end = old_buf + old_cap;
    for (size_t i = 0; i < p->num_fields; i++) {
        csv_field_t *f = &p->fields[i];
        if (f->data >= old_buf && f->data < old_end) {
            f->data = new_buf + (f->data - old_buf);
        }
    }
}

// ensure_capacity wrapper that also relocates p->fields[] pointers if the
// buffer was moved by a reallocation. Use whenever the resized buffer may
// be referenced by p->fields[].data.
static sonicsv_force_inline csv_error_t ensure_capacity_relocate_fields(
    char **buf, size_t *cap, size_t req, csv_parser_t *p) {
    if (*cap >= req) return CSV_OK;
    char *old_buf = *buf;
    size_t old_cap = *cap;
    csv_error_t err = ensure_capacity((void**)buf, cap, req, 1, p);
    if (sonicsv_unlikely(err != CSV_OK)) return err;
    csv_relocate_field_pointers(p, old_buf, old_cap, *buf);
    return err;
}

// Copy any p->fields[] entries whose data lies within [buf_start, buf_end)
// into field_data_pool, re-pointing the field at the pool. Used before an
// in-place memmove of `buf` (whose contents are about to be overwritten).
//
// The pool is grown once upfront so individual copies don't trigger further
// relocations; any prior pool entries are also relocated by the single grow.
static sonicsv_force_inline csv_error_t csv_stabilize_pending_fields(
    csv_parser_t *p, const char *buf_start, const char *buf_end) {
    if (p->num_fields == 0) return CSV_OK;

    size_t need = 0;
    for (size_t i = 0; i < p->num_fields; i++) {
        const csv_field_t *f = &p->fields[i];
        if (f->data >= buf_start && f->data < buf_end) {
            need += f->size + 1;
        }
    }
    if (need == 0) return CSV_OK;

    size_t target = p->field_data_pool_size + need;
    if (target > p->field_data_pool_capacity) {
        size_t reserve = p->field_data_pool_capacity == 0 && target < CSV_FIELD_DATA_POOL_INITIAL
                         ? CSV_FIELD_DATA_POOL_INITIAL : target;
        csv_error_t err = ensure_capacity_relocate_fields(
            &p->field_data_pool, &p->field_data_pool_capacity, reserve, p);
        if (sonicsv_unlikely(err != CSV_OK)) return err;
    }

    for (size_t i = 0; i < p->num_fields; i++) {
        csv_field_t *f = &p->fields[i];
        if (f->data >= buf_start && f->data < buf_end) {
            char *dst = p->field_data_pool + p->field_data_pool_size;
            memcpy(dst, f->data, f->size);
            dst[f->size] = '\0';
            p->field_data_pool_size += f->size + 1;
            f->data = dst;
        }
    }
    return CSV_OK;
}

 static sonicsv_always_inline csv_error_t report_error(csv_parser_t *p, csv_error_t e, const char *m) {
   p->stats.errors_encountered++;
   if (p->error_callback) p->error_callback(e, m, p->stats.total_rows_parsed + 1, p->error_callback_data);
   return e;
 }
 
 // Optimized field processing with branch prediction hints
 static sonicsv_force_inline csv_error_t add_field(csv_parser_t *p, const char *d, size_t s, bool q) {
   if (sonicsv_unlikely(s > p->options.max_field_size))
     return report_error(p, CSV_ERROR_FIELD_TOO_LARGE, "Field size exceeds max_field_size");

   // Pre-allocate fields array with better prediction
   if (sonicsv_unlikely(p->num_fields >= p->fields_capacity)) {
     if (sonicsv_unlikely(ensure_capacity((void**)&p->fields, &p->fields_capacity,
                                          p->num_fields + 1, sizeof(csv_field_t), p) != CSV_OK))
       return CSV_ERROR_OUT_OF_MEMORY;
   }

   const char *field_data = d;

   if (sonicsv_unlikely(q)) {
     // Quoted field processing - copy into pool. Used when source is unstable
     // (e.g., field_buffer that will be reused for the next quoted field).
     // For stable sources (input buffer), prefer add_field_ref to skip this copy.
     //
     // Growing the pool may relocate it; previously-emitted quoted fields'
     // `data` references would go stale. ensure_capacity_relocate_fields
     // updates them along with the move.
     size_t required_size = p->field_data_pool_size + s + 1;
     if (sonicsv_unlikely(required_size > p->field_data_pool_capacity)) {
       size_t reserve_size = p->field_data_pool_capacity == 0 && required_size < CSV_FIELD_DATA_POOL_INITIAL
                             ? CSV_FIELD_DATA_POOL_INITIAL : required_size;
       if (sonicsv_unlikely(ensure_capacity_relocate_fields(&p->field_data_pool,
                                                            &p->field_data_pool_capacity,
                                                            reserve_size, p) != CSV_OK))
         return CSV_ERROR_OUT_OF_MEMORY;
     }

     field_data = p->field_data_pool + p->field_data_pool_size;
     if (s) memcpy((char*)field_data, d, s);   // d may be NULL for an empty field
     ((char*)field_data)[s] = '\0';
     p->field_data_pool_size = required_size;
   } else if (sonicsv_unlikely(p->options.trim_whitespace && s > 0)) {
     // Unquoted field with trimming
     const char *start = d, *end = d + s;
     while (start < end && (*start == ' ' || *start == '\t')) start++;
     while (end > start && (end[-1] == ' ' || end[-1] == '\t')) end--;
     field_data = start;
     s = end - start;
   }

   // Track row size incrementally; max_row_size is enforced once per row in
   // finish_row (a per-field branch here was a measurable hot-path tax on
   // wide CSVs and matches the original semantics).
   p->current_row_size += s;

   // Store field with likely branch prediction
   csv_field_t *field = &p->fields[p->num_fields++];
   field->data = field_data;
   field->size = s;
   field->quoted = q;

   // Cheap integer-only stat update; averages computed lazily in get_stats.
   p->stats.total_fields_parsed++;
   p->sum_field_size += s;

   return CSV_OK;
 }

// Zero-copy variant: caller guarantees `d` remains valid for the duration of
// the row callback (true for pointers into the current input buffer or into
// the parser-owned unparsed_buffer that won't be reallocated mid-call). Used
// by the IN_QUOTED_FIELD fast path to skip both the field_buffer round-trip
// and the field_data_pool copy when no `""` escape was encountered.
static sonicsv_force_inline csv_error_t add_field_ref(csv_parser_t *p, const char *d, size_t s, bool q) {
  if (sonicsv_unlikely(s > p->options.max_field_size))
    return report_error(p, CSV_ERROR_FIELD_TOO_LARGE, "Field size exceeds max_field_size");

  if (sonicsv_unlikely(p->num_fields >= p->fields_capacity)) {
    if (sonicsv_unlikely(ensure_capacity((void**)&p->fields, &p->fields_capacity,
                                         p->num_fields + 1, sizeof(csv_field_t), p) != CSV_OK))
      return CSV_ERROR_OUT_OF_MEMORY;
  }

  const char *field_data = d;
  if (sonicsv_unlikely(!q && p->options.trim_whitespace && s > 0)) {
    const char *start = d, *end = d + s;
    while (start < end && (*start == ' ' || *start == '\t')) start++;
    while (end > start && (end[-1] == ' ' || end[-1] == '\t')) end--;
    field_data = start;
    s = end - start;
  }

  p->current_row_size += s;

  csv_field_t *field = &p->fields[p->num_fields++];
  field->data = field_data;
  field->size = s;
  field->quoted = q;

  p->stats.total_fields_parsed++;
  p->sum_field_size += s;
  return CSV_OK;
}
 
 static sonicsv_force_inline csv_error_t finish_row(csv_parser_t *p) {
   // A "blank line" produces num_fields==1 with a single zero-byte unquoted
   // field (the FIELD_START path adds an empty field before calling
   // finish_row on a bare \n / \r). Treat that as the empty-line case so
   // ignore_empty_lines actually has an effect — the prior `num_fields==0`
   // guard never fires in practice.
   if (p->options.ignore_empty_lines &&
       (p->num_fields == 0 ||
        (p->num_fields == 1 && p->fields[0].size == 0 && !p->fields[0].quoted))) {
     // The skipped line's empty field was counted by add_field; uncount it
     // so stats match the fast path (which never counts it).
     p->stats.total_fields_parsed -= p->num_fields;
     p->num_fields = 0;
     p->current_row_size = 0;
     return CSV_OK;
   }

   if (sonicsv_unlikely(p->current_row_size > p->options.max_row_size))
     return report_error(p, CSV_ERROR_ROW_TOO_LARGE, "Row size exceeds max_row_size");

   p->stats.total_rows_parsed++;
   p->sum_row_size += p->current_row_size;

   if (p->row_callback) {
     csv_row_t row = {p->fields, p->num_fields, p->stats.total_rows_parsed, (size_t)p->current_row_start_offset, 0};
     p->row_callback(&row, p->row_callback_data);
   }

   p->num_fields = 0;
   p->current_row_size = 0;
   // Copies of quoted/stabilized fields only need to live for the callback;
   // without this reset the pool grows with every such field in the input.
   p->field_data_pool_size = 0;
   return CSV_OK;
 }
 
 static sonicsv_force_inline csv_error_t append_to_field_buffer(csv_parser_t *p, const char *s, size_t l) {
   if (sonicsv_unlikely(p->field_buffer_pos + l > p->options.max_field_size))
     return report_error(p, CSV_ERROR_FIELD_TOO_LARGE, "Field size exceeds max_field_size");
   size_t required_size = p->field_buffer_pos + l;
   size_t reserve_size = p->field_buffer_capacity == 0 && required_size < CSV_INITIAL_BUFFER_CAPACITY
                         ? CSV_INITIAL_BUFFER_CAPACITY : required_size;
   if (sonicsv_unlikely(ensure_capacity((void**)&p->field_buffer, &p->field_buffer_capacity,
                                        reserve_size, 1, p) != CSV_OK))
     return CSV_ERROR_OUT_OF_MEMORY;
 
   memcpy(p->field_buffer + p->field_buffer_pos, s, l);
   p->field_buffer_pos += l;
   return CSV_OK;
 }
 
// UTF-8 BOM detection constant
static const unsigned char CSV_UTF8_BOM[3] = {0xEF, 0xBB, 0xBF};

#ifdef HAVE_SSE4_2
SONICSV_TARGET("sse4.2")
static sonicsv_hot const char* csv_sse42_find_delim_or_newline(const char *d, size_t s, char delim) {
    const __m128i v_delim = _mm_set1_epi8(delim);
    const __m128i v_nl = _mm_set1_epi8('\n');
    const __m128i v_cr = _mm_set1_epi8('\r');
    size_t i = 0;

    for (; i + 32 <= s; i += 32) {
        const __m128i b0 = _mm_loadu_si128((const __m128i*)(d + i));
        const __m128i b1 = _mm_loadu_si128((const __m128i*)(d + i + 16));
        const __m128i c0 = _mm_or_si128(_mm_or_si128(_mm_cmpeq_epi8(b0, v_delim), _mm_cmpeq_epi8(b0, v_nl)), _mm_cmpeq_epi8(b0, v_cr));
        const __m128i c1 = _mm_or_si128(_mm_or_si128(_mm_cmpeq_epi8(b1, v_delim), _mm_cmpeq_epi8(b1, v_nl)), _mm_cmpeq_epi8(b1, v_cr));
        if (_mm_movemask_epi8(_mm_or_si128(c0, c1))) {
            uint32_t m0 = (uint32_t)_mm_movemask_epi8(c0);
            if (m0) return d + i + sonicsv_ctz32(m0);
            uint32_t m1 = (uint32_t)_mm_movemask_epi8(c1);
            return d + i + 16 + sonicsv_ctz32(m1);
        }
    }
    for (; i + 16 <= s; i += 16) {
        __m128i chunk = _mm_loadu_si128((const __m128i*)(d + i));
        __m128i cmp = _mm_or_si128(_mm_or_si128(_mm_cmpeq_epi8(chunk, v_delim),
                                                _mm_cmpeq_epi8(chunk, v_nl)),
                                   _mm_cmpeq_epi8(chunk, v_cr));
        uint32_t mask = (uint32_t)_mm_movemask_epi8(cmp);
        if (mask) return d + i + sonicsv_ctz32(mask);
    }

    return NULL;
}
#endif

#ifdef HAVE_AVX
SONICSV_TARGET("avx")
static sonicsv_hot const char* csv_avx_find_delim_or_newline(const char *d, size_t s, char delim) {
    const __m128i v_delim = _mm_set1_epi8(delim);
    const __m128i v_nl = _mm_set1_epi8('\n');
    const __m128i v_cr = _mm_set1_epi8('\r');
    size_t i = 0;

    for (; i + 32 <= s; i += 32) {
        const __m128i b0 = _mm_loadu_si128((const __m128i*)(d + i));
        const __m128i b1 = _mm_loadu_si128((const __m128i*)(d + i + 16));
        const __m128i c0 = _mm_or_si128(_mm_or_si128(_mm_cmpeq_epi8(b0, v_delim), _mm_cmpeq_epi8(b0, v_nl)), _mm_cmpeq_epi8(b0, v_cr));
        const __m128i c1 = _mm_or_si128(_mm_or_si128(_mm_cmpeq_epi8(b1, v_delim), _mm_cmpeq_epi8(b1, v_nl)), _mm_cmpeq_epi8(b1, v_cr));
        if (_mm_movemask_epi8(_mm_or_si128(c0, c1))) {
            uint32_t m0 = (uint32_t)_mm_movemask_epi8(c0);
            if (m0) return d + i + sonicsv_ctz32(m0);
            uint32_t m1 = (uint32_t)_mm_movemask_epi8(c1);
            return d + i + 16 + sonicsv_ctz32(m1);
        }
    }
    for (; i + 16 <= s; i += 16) {
        __m128i chunk = _mm_loadu_si128((const __m128i*)(d + i));
        __m128i cmp = _mm_or_si128(_mm_or_si128(_mm_cmpeq_epi8(chunk, v_delim),
                                                _mm_cmpeq_epi8(chunk, v_nl)),
                                   _mm_cmpeq_epi8(chunk, v_cr));
        uint32_t mask = (uint32_t)_mm_movemask_epi8(cmp);
        if (mask) return d + i + sonicsv_ctz32(mask);
    }

    return NULL;
}
#endif

#ifdef HAVE_AVX512
SONICSV_TARGET("avx512f,avx512bw,bmi")
static sonicsv_hot const char* csv_avx512_find_delim_or_newline(const char *d, size_t s, char delim) {
    const __m512i v_delim = _mm512_set1_epi8(delim);
    const __m512i v_nl = _mm512_set1_epi8('\n');
    const __m512i v_cr = _mm512_set1_epi8('\r');
    size_t i = 0;

    for (; i + 128 <= s; i += 128) {
        const __m512i b0 = _mm512_loadu_si512((const void*)(d + i));
        const __m512i b1 = _mm512_loadu_si512((const void*)(d + i + 64));
        const __mmask64 m0 = _mm512_cmpeq_epi8_mask(b0, v_delim) |
                             _mm512_cmpeq_epi8_mask(b0, v_nl) |
                             _mm512_cmpeq_epi8_mask(b0, v_cr);
        const __mmask64 m1 = _mm512_cmpeq_epi8_mask(b1, v_delim) |
                             _mm512_cmpeq_epi8_mask(b1, v_nl) |
                             _mm512_cmpeq_epi8_mask(b1, v_cr);
        if (m0 | m1) {
            if (m0) return d + i + sonicsv_ctz64((uint64_t)m0);
            return d + i + 64 + sonicsv_ctz64((uint64_t)m1);
        }
    }
    for (; i + 64 <= s; i += 64) {
        __m512i chunk = _mm512_loadu_si512((const void*)(d + i));
        __mmask64 mask = _mm512_cmpeq_epi8_mask(chunk, v_delim) |
                         _mm512_cmpeq_epi8_mask(chunk, v_nl) |
                         _mm512_cmpeq_epi8_mask(chunk, v_cr);
        if (mask) return d + i + sonicsv_ctz64((uint64_t)mask);
    }

    return NULL;
}
#endif

#ifdef HAVE_AVX2
SONICSV_TARGET("avx2,bmi")
static sonicsv_hot const char* csv_avx2_find_delim_or_newline(const char *d, size_t s, char delim) {
    const __m256i v_delim = _mm256_set1_epi8(delim);
    const __m256i v_nl = _mm256_set1_epi8('\n');
    const __m256i v_cr = _mm256_set1_epi8('\r');
    size_t i = 0;

    for (; i + 64 <= s; i += 64) {
        const __m256i b0 = _mm256_loadu_si256((const __m256i*)(d + i));
        const __m256i b1 = _mm256_loadu_si256((const __m256i*)(d + i + 32));
        const __m256i c0 = _mm256_or_si256(_mm256_or_si256(_mm256_cmpeq_epi8(b0, v_delim), _mm256_cmpeq_epi8(b0, v_nl)), _mm256_cmpeq_epi8(b0, v_cr));
        const __m256i c1 = _mm256_or_si256(_mm256_or_si256(_mm256_cmpeq_epi8(b1, v_delim), _mm256_cmpeq_epi8(b1, v_nl)), _mm256_cmpeq_epi8(b1, v_cr));
        if (_mm256_movemask_epi8(_mm256_or_si256(c0, c1))) {
            uint32_t m0 = (uint32_t)_mm256_movemask_epi8(c0);
            if (m0) return d + i + sonicsv_ctz32(m0);
            uint32_t m1 = (uint32_t)_mm256_movemask_epi8(c1);
            return d + i + 32 + sonicsv_ctz32(m1);
        }
    }
    for (; i + 32 <= s; i += 32) {
        __m256i chunk = _mm256_loadu_si256((const __m256i*)(d + i));
        __m256i cmp = _mm256_or_si256(_mm256_or_si256(_mm256_cmpeq_epi8(chunk, v_delim),
                                                      _mm256_cmpeq_epi8(chunk, v_nl)),
                                      _mm256_cmpeq_epi8(chunk, v_cr));
        uint32_t mask = (uint32_t)_mm256_movemask_epi8(cmp);
        if (mask) return d + i + sonicsv_ctz32(mask);
    }

    return NULL;
}
#endif

#ifdef HAVE_NEON
static sonicsv_hot const char* csv_neon_find_delim_or_newline(const char *d, size_t s, char delim) {
    if (sonicsv_unlikely(s < 16)) return NULL;
    static const uint8_t crlf_tbl[16] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0, 0, 0xFF, 0, 0};
    const uint8x16_t v_delim = vdupq_n_u8((uint8_t)delim);
    const uint8x16_t v_crlf = vld1q_u8(crlf_tbl);

    size_t i = 0;
    // 64-byte unrolled loop with single reduction check for long fields;
    // vqtbl1q_u8 matches both '\n' and '\r' in one instruction.
    for (; i + 64 <= s; i += 64) {
        const uint8_t *p = (const uint8_t *)(d + i);
        const uint8x16_t c0 = vld1q_u8(p);
        const uint8x16_t c1 = vld1q_u8(p + 16);
        const uint8x16_t c2 = vld1q_u8(p + 32);
        const uint8x16_t c3 = vld1q_u8(p + 48);
        const uint8x16_t m0 = vorrq_u8(vceqq_u8(c0, v_delim), vqtbl1q_u8(v_crlf, c0));
        const uint8x16_t m1 = vorrq_u8(vceqq_u8(c1, v_delim), vqtbl1q_u8(v_crlf, c1));
        const uint8x16_t m2 = vorrq_u8(vceqq_u8(c2, v_delim), vqtbl1q_u8(v_crlf, c2));
        const uint8x16_t m3 = vorrq_u8(vceqq_u8(c3, v_delim), vqtbl1q_u8(v_crlf, c3));
        const uint8x16_t any = vorrq_u8(vorrq_u8(m0, m1), vorrq_u8(m2, m3));
        if (vmaxvq_u32(vreinterpretq_u32_u8(any)) != 0) {
            uint64_t k0 = vget_lane_u64(vreinterpret_u64_u8(vshrn_n_u16(vreinterpretq_u16_u8(m0), 4)), 0);
#if SONICSV_BIG_ENDIAN
            k0 = csv_bswap64(k0);
#endif
            if (k0) return d + i + (sonicsv_ctz64(k0) >> 2);
            uint64_t k1 = vget_lane_u64(vreinterpret_u64_u8(vshrn_n_u16(vreinterpretq_u16_u8(m1), 4)), 0);
#if SONICSV_BIG_ENDIAN
            k1 = csv_bswap64(k1);
#endif
            if (k1) return d + i + 16 + (sonicsv_ctz64(k1) >> 2);
            uint64_t k2 = vget_lane_u64(vreinterpret_u64_u8(vshrn_n_u16(vreinterpretq_u16_u8(m2), 4)), 0);
#if SONICSV_BIG_ENDIAN
            k2 = csv_bswap64(k2);
#endif
            if (k2) return d + i + 32 + (sonicsv_ctz64(k2) >> 2);
            uint64_t k3 = vget_lane_u64(vreinterpret_u64_u8(vshrn_n_u16(vreinterpretq_u16_u8(m3), 4)), 0);
#if SONICSV_BIG_ENDIAN
            k3 = csv_bswap64(k3);
#endif
            return d + i + 48 + (sonicsv_ctz64(k3) >> 2);
        }
    }
    for (; i + 16 <= s; i += 16) {
        const uint8x16_t chunk = vld1q_u8((const uint8_t*)(d + i));
        const uint8x16_t cmp = vorrq_u8(vceqq_u8(chunk, v_delim), vqtbl1q_u8(v_crlf, chunk));
        uint64_t mask = vget_lane_u64(
            vreinterpret_u64_u8(vshrn_n_u16(vreinterpretq_u16_u8(cmp), 4)), 0);
#if SONICSV_BIG_ENDIAN
        mask = csv_bswap64(mask);
#endif
        if (mask) return d + i + (sonicsv_ctz64(mask) >> 2);
    }
    return NULL;
}
#endif

// Find the end of an unquoted field: the first delimiter, '\n' or '\r'.
// Quotes are deliberately not searched for: in non-strict mode a quote inside
// an unquoted field is a literal byte (callers check field starts for quotes).
static sonicsv_always_inline const char* csv_find_delim_or_newline(const char *d, size_t s, char delim, uint32_t features) {
    (void)features;  // unused in builds without x86 SIMD
    if (s == 0) return NULL;

    size_t i = 0;
    uint64_t bc_delim = SWAR_BROADCAST(delim);
    uint64_t bc_nl = SWAR_BROADCAST('\n');
    uint64_t bc_cr = SWAR_BROADCAST('\r');

#if !defined(__x86_64__) && !defined(_M_X64)
    (void)features;
#ifdef HAVE_NEON
    // On AArch64 NEON, a 16-byte vector scan has negligible setup cost and
    // beats an 8-round SWAR prefix immediately for inputs >= 16 bytes.
    if (sonicsv_likely(s >= 16)) {
        const char *found = csv_neon_find_delim_or_newline(d, s, delim);
        if (found) return found;
        i = s & ~(size_t)15;
    }
#endif

    for (; i + 8 <= s; i += 8) {
        uint64_t chunk;
        memcpy(&chunk, d + i, 8);

        uint64_t combined = SWAR_HAS_ZERO(chunk ^ bc_delim) |
                            SWAR_HAS_ZERO(chunk ^ bc_nl) |
                            SWAR_HAS_ZERO(chunk ^ bc_cr);
        if (combined) {
            int pos_offset = csv_swar_find_first(combined);
            return d + i + pos_offset;
        }
    }

    for (; i < s; i++) {
        char c = d[i];
        if (c == delim || c == '\n' || c == '\r') return d + i;
    }

    return NULL;
#else
    // Check the first cache line with low-overhead SWAR before paying the
    // setup cost for wider SIMD scans.
    size_t prefix_end = s < SONICSV_CACHE_LINE_SIZE ? s : SONICSV_CACHE_LINE_SIZE;
    for (; i + 8 <= prefix_end; i += 8) {
        uint64_t chunk;
        memcpy(&chunk, d + i, 8);

        uint64_t combined = SWAR_HAS_ZERO(chunk ^ bc_delim) |
                            SWAR_HAS_ZERO(chunk ^ bc_nl) |
                            SWAR_HAS_ZERO(chunk ^ bc_cr);
        if (combined) {
            int pos_offset = csv_swar_find_first(combined);
            return d + i + pos_offset;
        }
    }
    for (; i < prefix_end; i++) {
        char c = d[i];
        if (c == delim || c == '\n' || c == '\r') return d + i;
    }

#ifdef HAVE_AVX512
    if (sonicsv_likely(features & CSV_SIMD_AVX512)) {
        const size_t simd_size = s - i;
        const char *found = csv_avx512_find_delim_or_newline(d + i, simd_size, delim);
        if (found) return found;
        i += simd_size & ~(size_t)63;
    } else
#endif
#ifdef HAVE_AVX2
    if (sonicsv_likely(features & CSV_SIMD_AVX2)) {
        const size_t simd_size = s - i;
        const char *found = csv_avx2_find_delim_or_newline(d + i, simd_size, delim);
        if (found) return found;
        i += simd_size & ~(size_t)31;
    } else
#endif
#ifdef HAVE_AVX
    if (sonicsv_likely(features & CSV_SIMD_AVX)) {
        const size_t simd_size = s - i;
        const char *found = csv_avx_find_delim_or_newline(d + i, simd_size, delim);
        if (found) return found;
        i += simd_size & ~(size_t)15;
    } else
#endif
#ifdef HAVE_SSE4_2
    if (sonicsv_likely(features & CSV_SIMD_SSE4_2)) {
        const size_t simd_size = s - i;
        const char *found = csv_sse42_find_delim_or_newline(d + i, simd_size, delim);
        if (found) return found;
        i += simd_size & ~(size_t)15;
    }
#endif

    for (; i + 8 <= s; i += 8) {
        uint64_t chunk;
        memcpy(&chunk, d + i, 8);

        uint64_t combined = SWAR_HAS_ZERO(chunk ^ bc_delim) |
                            SWAR_HAS_ZERO(chunk ^ bc_nl) |
                            SWAR_HAS_ZERO(chunk ^ bc_cr);
        if (combined) {
            int pos_offset = csv_swar_find_first(combined);
            return d + i + pos_offset;
        }
    }

    for (; i < s; i++) {
        char c = d[i];
        if (c == delim || c == '\n' || c == '\r') return d + i;
    }

    return NULL;
#endif
}

// ---------------------------------------------------------------------------
// Fast path (non-strict mode, no whitespace trimming).
//
// The fast path is the primary engine for well-formed input. csv_parse_buffer
// enters it at a row boundary; it parses whole rows — unquoted fields, quoted
// fields and `""` escapes — until it reaches the end of the buffer or meets
// something it deliberately leaves to the general state machine:
//   - an unclosed quote,
//   - a closing quote followed by anything but a delimiter / CR / LF / EOF,
//   - an escaped field larger than max_field_size,
//   - for a non-final buffer, the trailing partial row.
// It then "bails": it drops the fields of the row in progress (none of them
// were delivered) and reports via *consumed the start of that row, so the
// state machine resumes exactly at a row boundary. Every byte before
// *consumed belongs to rows already delivered to the row callback.
//
// The SIMD chunk loops build a separator bitmask (delimiter, CR, LF) per chunk
// and iterate its set bits (csv_fast_drain). In non-strict mode a quote is only
// meaningful at the start of a field, so a quote-free chunk needs no per-field
// quote check. From a chunk that contains the quote character, the quoted
// block runner (csv_fast_quoted_run) takes over until the input looks
// quote-free again; it leaves irregular quoting and long fields to the
// per-field walker (csv_fast_walk), which also handles the sub-chunk tail and
// builds without SIMD.
// ---------------------------------------------------------------------------

// Internal status: "stop here and let the state machine take over". Never
// escapes csv_parse_fast.
#define CSV_FAST_BAIL ((csv_error_t)-1000)

// Below this many bytes the general loop is used directly: the fast path's
// setup is not worth it for a handful of fields.
#define CSV_FAST_MIN_BYTES 64

typedef struct {
    const char *buf;          // region start; row offsets are relative to it
    const char *end;
    const char *row_start;
    const char *field_start;
    size_t row_extra;         // raw bytes of the current row that are not field content (quotes)
    uint64_t base_offset;     // absolute input offset of buf
    size_t max_field;
    size_t max_row;
    char delim;
    char quote;
    bool double_quote;
    bool is_final;
} csv_fast_ctx_t;

static sonicsv_force_inline csv_error_t csv_fast_emit_field(
    csv_parser_t *p, const csv_fast_ctx_t *c, const char *data, size_t size, bool quoted) {
    if (sonicsv_unlikely(size > c->max_field))
        return report_error(p, CSV_ERROR_FIELD_TOO_LARGE, "Field size exceeds max_field_size");
    if (sonicsv_unlikely(p->num_fields >= p->fields_capacity)) {
        if (ensure_capacity((void**)&p->fields, &p->fields_capacity,
                            p->num_fields + 1, sizeof(csv_field_t), p) != CSV_OK)
            return CSV_ERROR_OUT_OF_MEMORY;
    }
    csv_field_t *f = &p->fields[p->num_fields++];
    f->data = data;
    f->size = size;
    f->quoted = quoted;
    return CSV_OK;
}

// Deliver the row in p->fields. `term` is the row terminator (CR/LF) or end
// of input for an unterminated final row. Field content size is derived from
// the raw span: every byte between row_start and term is field content except
// the num_fields-1 delimiters and the quote/escape bytes counted in row_extra.
static sonicsv_force_inline csv_error_t csv_fast_emit_row(
    csv_parser_t *p, csv_fast_ctx_t *c, const char *term) {
    size_t row_size = (size_t)(term - c->row_start) - (p->num_fields - 1) - c->row_extra;
    c->row_extra = 0;
    // ignore_empty_lines: a blank line is one zero-byte unquoted field (same
    // rule as finish_row).
    if (p->options.ignore_empty_lines &&
        p->num_fields == 1 && p->fields[0].size == 0 && !p->fields[0].quoted) {
        p->num_fields = 0;
        return CSV_OK;
    }
    if (sonicsv_unlikely(row_size > c->max_row))
        return report_error(p, CSV_ERROR_ROW_TOO_LARGE, "Row size exceeds max_row_size");
    p->stats.total_rows_parsed++;
    p->stats.total_fields_parsed += p->num_fields;
    p->sum_field_size += row_size;
    p->sum_row_size += row_size;
    if (p->row_callback) {
        csv_row_t row = {p->fields, p->num_fields, p->stats.total_rows_parsed,
                         (size_t)(c->base_offset + (uint64_t)(c->row_start - c->buf)), 0};
        p->row_callback(&row, p->row_callback_data);
    }
    p->num_fields = 0;
    p->field_data_pool_size = 0;  // unescaped field copies only live for the callback
    return CSV_OK;
}

// Advance past a row terminator at `term`, folding CRLF into one terminator.
static sonicsv_force_inline void csv_fast_next_row(csv_parser_t *p, csv_fast_ctx_t *c, const char *term) {
    const char *next = term + 1;
    if (*term == '\r') {
        if (next < c->end) {
            if (*next == '\n') next++;
        } else if (!c->is_final) {
            p->pending_lf_skip = true;  // the LF may arrive at the start of the next chunk
        }
    }
    c->row_start = next;
    c->field_start = next;
}

// Handle a separator found by a SIMD mask: emit the unquoted field ending at
// `sep` and, for CR/LF, the row.
static sonicsv_force_inline csv_error_t csv_fast_match(csv_parser_t *p, csv_fast_ctx_t *c, const char *sep) {
    // The LF of a CRLF was already consumed with its CR (possibly in the
    // previous chunk).
    if (sonicsv_unlikely(sep < c->field_start)) return CSV_OK;
    csv_error_t err = csv_fast_emit_field(p, c, c->field_start, (size_t)(sep - c->field_start), false);
    if (sonicsv_unlikely(err != CSV_OK)) return err;
    if (sonicsv_likely(*sep == c->delim)) {
        c->field_start = sep + 1;
        return CSV_OK;
    }
    err = csv_fast_emit_row(p, c, sep);
    if (sonicsv_unlikely(err != CSV_OK)) return err;
    csv_fast_next_row(p, c, sep);
    return CSV_OK;
}

// Drain the separators of one quote-free SIMD chunk, one at a time. `mask`
// has one set bit per separator (bit i = byte base[i]). This is the general
// fallback of the block path below (csv_fast_block), used when the field array
// must grow or a field may exceed max_field_size. The field cursor, field array
// and counters live in locals: stores into p->fields[] may alias any size_t,
// and keeping these in the parser/context structs would force a reload after
// every field.
static sonicsv_force_inline csv_error_t csv_fast_drain(csv_parser_t *p, csv_fast_ctx_t *c,
                                                       const char *base, uint64_t mask) {
    const char delim = c->delim;
    const size_t max_field = c->max_field;
    const char *fs = c->field_start;
    csv_field_t *fields = p->fields;
    size_t nf = p->num_fields;
    size_t cap = p->fields_capacity;
    csv_error_t err;
    while (mask) {
        const char *sep = base + sonicsv_ctz64(mask);
        mask &= mask - 1;
        if (sonicsv_unlikely(sep < fs)) continue;  // LF of an already-consumed CRLF
        const size_t fsize = (size_t)(sep - fs);
        if (sonicsv_unlikely(nf >= cap || fsize > max_field)) {
            // Grow the field array or report the oversize field.
            p->num_fields = nf;
            c->field_start = fs;
            if ((err = csv_fast_match(p, c, sep)) != CSV_OK) return err;
            fs = c->field_start;
            fields = p->fields;
            nf = p->num_fields;
            cap = p->fields_capacity;
            continue;
        }
        fields[nf].data = fs;
        fields[nf].size = fsize;
        fields[nf].quoted = false;
        nf++;
        if (sonicsv_likely(*sep == delim)) {
            fs = sep + 1;
            continue;
        }
        p->num_fields = nf;
        if ((err = csv_fast_emit_row(p, c, sep)) != CSV_OK) return err;
        csv_fast_next_row(p, c, sep);
        fs = c->field_start;
        nf = 0;
    }
    p->num_fields = nf;
    c->field_start = fs;
    return CSV_OK;
}

// Block path for quote-free 64-byte blocks.
//
// With short fields the cost is per field, not per byte, and it is dominated
// by branch mispredictions: draining a mask one separator at a time branches on
// every separator (delimiter or row end?) and on every loop exit, and neither
// is predictable when field lengths vary. The block path removes both from the
// per-field work:
//   1. It writes the fields of the whole block unconditionally, 8 per step
//      (csv_fast_block). Steps past the last separator write filler entries
//      into spare capacity, which the next block overwrites.
//   2. Row ends come from a separate newline mask, so only rows, not fields,
//      take a branch. The rows of a block are delivered in place: the fields
//      of consecutive rows sit back to back in p->fields and each row is
//      passed to the callback as a slice of it (csv_fast_deliver_row). The
//      array is compacted only when it runs out of spare capacity.
// The LF of a CRLF is removed from both masks up front; the field after the
// CRLF is then patched to start past the LF.
//
// csv_fast_blk_t holds the block path's state in the SIMD loop's locals; while
// it is active, p->num_fields, c->field_start and c->row_start are stale.
// csv_fast_blk_end hands the state back (the row in progress at p->fields[0],
// as everywhere else) before anything else touches the parser.
typedef struct {
    csv_field_t *fields;    // p->fields
    size_t limit;           // fill p->fields only while nf + CSV_FAST_BLOCK_SLOTS <= limit
    size_t row_first;       // index of the first field of the row in progress
    size_t nf;              // one past the last written field
    const char *fs;         // start of the field in progress
    const char *row_start;  // start of the row in progress
    uint64_t cr_carry;      // 1 when the previous block ended with a CR
} csv_fast_blk_t;

// Field slots a block may write, filler included: at most one per byte, plus
// up to 3 filler slots from 4-way unrolling.
#define CSV_FAST_BLOCK_SLOTS 68

static sonicsv_force_inline int csv_popcount64(uint64_t x) {
#if defined(__GNUC__) || defined(__clang__)
    return __builtin_popcountll(x);
#elif defined(_MSC_VER) && defined(_M_X64) && defined(HAVE_SSE4_2)
    return (int)__popcnt64(x);
#else
    x = x - ((x >> 1) & 0x5555555555555555ull);
    x = (x & 0x3333333333333333ull) + ((x >> 2) & 0x3333333333333333ull);
    x = (x + (x >> 4)) & 0x0F0F0F0F0F0F0F0Full;
    return (int)((x * 0x0101010101010101ull) >> 56);
#endif
}

static sonicsv_force_inline void csv_fast_blk_begin(csv_parser_t *p, const csv_fast_ctx_t *c,
                                                    csv_fast_blk_t *b) {
    b->fields = p->fields;
    // Fields inside a block are shorter than 64 bytes, so only the first
    // field of each block needs a max_field_size check, unless the limit is
    // tiny: then the block path stays off and every block takes the drain.
    b->limit = c->max_field >= 64 ? p->fields_capacity : 0;
    b->row_first = 0;
    b->nf = p->num_fields;
    b->fs = c->field_start;
    b->row_start = c->row_start;
    b->cr_carry = 0;  // entered at a field start: any CRLF before it is consumed
}

static sonicsv_force_inline void csv_fast_blk_end(csv_parser_t *p, csv_fast_ctx_t *c,
                                                  csv_fast_blk_t *b) {
    const size_t n = b->nf - b->row_first;
    if (b->row_first) memmove(b->fields, b->fields + b->row_first, n * sizeof(csv_field_t));
    p->num_fields = n;
    c->field_start = b->fs;
    c->row_start = b->row_start;
}

// csv_fast_emit_row for a row stored at `row` (a slice of p->fields) rather
// than at p->fields[0], starting at b->row_start.
static sonicsv_force_inline csv_error_t csv_fast_deliver_row(
    csv_parser_t *p, csv_fast_ctx_t *c, const csv_fast_blk_t *b,
    csv_field_t *row, size_t n, const char *term) {
    const size_t row_size = (size_t)(term - b->row_start) - (n - 1) - c->row_extra;
    if (sonicsv_unlikely(row_size > c->max_row)) {
        // Report with the state handed back, as csv_fast_emit_row expects it.
        memmove(p->fields, row, n * sizeof(csv_field_t));
        p->num_fields = n;
        c->row_start = b->row_start;
        return csv_fast_emit_row(p, c, term);
    }
    c->row_extra = 0;
    if (p->options.ignore_empty_lines && n == 1 && row[0].size == 0 && !row[0].quoted)
        return CSV_OK;
    p->stats.total_rows_parsed++;
    p->stats.total_fields_parsed += n;
    p->sum_field_size += row_size;
    p->sum_row_size += row_size;
    if (p->row_callback) {
        csv_row_t r = {row, n, p->stats.total_rows_parsed,
                       (size_t)(c->base_offset + (uint64_t)(b->row_start - c->buf)), 0};
        p->row_callback(&r, p->row_callback_data);
    }
    p->field_data_pool_size = 0;  // unescaped field copies only live for the callback
    return CSV_OK;
}

// Parse one quote-free 64-byte block at `base`. `sep` has a bit per delimiter,
// CR and LF; `nl` a bit per CR and LF; `cr` a bit per CR.
static sonicsv_force_inline csv_error_t csv_fast_block(csv_parser_t *p, csv_fast_ctx_t *c,
                                                       csv_fast_blk_t *b, const char *base,
                                                       uint64_t sep, uint64_t nl, uint64_t cr) {
    // The LF of a CRLF is not a separator: the CR ends the row and the next
    // field starts after the LF.
    const uint64_t folded_lf = nl & ~cr & ((cr << 1) | b->cr_carry);
    b->cr_carry = cr >> 63;
    sep &= ~folded_lf;
    nl &= ~folded_lf;
    if (!sep) return CSV_OK;  // the field in progress continues

    size_t nf = b->nf;
    const unsigned first = (unsigned)sonicsv_ctz64(sep);
    if (sonicsv_unlikely(nf + CSV_FAST_BLOCK_SLOTS > b->limit)) {
        // Reclaim already-delivered rows in place before falling back to drain.
        if (b->row_first > 0) {
            const size_t rem = nf - b->row_first;
            if (rem) memmove(b->fields, b->fields + b->row_first, rem * sizeof(csv_field_t));
            b->row_first = 0;
            b->nf = nf = rem;
        }
    }
    if (sonicsv_unlikely(nf + CSV_FAST_BLOCK_SLOTS > b->limit ||
                         (size_t)(base + first - b->fs) > c->max_field)) {
        // Out of spare slots (huge single row) or possibly oversize first field:
        // hand the state back and drain this block the general way.
        csv_fast_blk_end(p, c, b);
        csv_error_t err = csv_fast_drain(p, c, base, sep);
        const uint64_t carry = b->cr_carry;
        csv_fast_blk_begin(p, c, b);
        b->cr_carry = carry;
        return err;
    }

    // 1. Fields: no data-dependent branches but the step count.
    // 8-way unrolling avoids loop-exit mispredictions on typical 10-byte fields
    // (5-8 separators per 64-byte block).
    {
        csv_field_t *out = b->fields + nf;
        const char *start = b->fs;
        uint64_t m = sep;
        if (m & (m - 1)) {
            do {
                for (int j = 0; j < 8; j++) {
                    // Bit 63 stands in once m is empty: filler entries then
                    // stay inside the block.
                    const char *s = base + sonicsv_ctz64(m | (1ull << 63));
                    out[j].data = start;
                    out[j].size = (size_t)(s - start);
                    out[j].quoted = false;
                    start = s + 1;
                    m &= m - 1;
                }
                out += 8;
            } while (m);
        } else {  // one separator: typical inside long fields
            out->data = start;
            out->size = (size_t)(base + first - start);
            out->quoted = false;
        }
    }
    const size_t blk_first = nf;
    nf += (sep & (sep - 1)) ? (size_t)csv_popcount64(sep) : 1u;
    const char *fs = base + 64 - sonicsv_clz64(sep);  // after the last separator

    // 2. Rows.
    while (nl) {
        const int t = sonicsv_ctz64(nl);
        nl &= nl - 1;
        const char *term = base + t;
        // Fields of this block up to and including the one `term` ends.
        // Fast path: when this newline is the last separator in the block,
        // skip the popcount completely (saves ~11 cycles on ARM64).
        const size_t row_end = (sep >> t) == 1ull
            ? nf
            : blk_first + (size_t)csv_popcount64(sep & ((2ull << t) - 1));
        csv_error_t err = csv_fast_deliver_row(p, c, b, b->fields + b->row_first,
                                               row_end - b->row_first, term);
        if (sonicsv_unlikely(err != CSV_OK)) return err;
        b->row_first = row_end;
        b->row_start = term + 1;
        if (sonicsv_unlikely((cr >> t) & 1)) {
            csv_fast_next_row(p, c, term);
            // Step the next field over the LF of a CRLF: the block's next
            // field, or the field in progress if this was its last separator.
            const size_t lf = (size_t)(c->row_start - b->row_start);
            b->row_start = c->row_start;
            if (row_end < nf) {
                b->fields[row_end].data += lf;
                b->fields[row_end].size -= lf;
            } else {
                fs += lf;
            }
        }
    }
    b->nf = nf;
    b->fs = fs;
    return CSV_OK;
}

// Make room for n more bytes in field_data_pool. Growing the pool relocates
// the pointers of already-emitted fields that live in it.
static sonicsv_force_inline csv_error_t csv_pool_reserve(csv_parser_t *p, size_t n) {
    size_t required = p->field_data_pool_size + n;
    if (sonicsv_unlikely(required > p->field_data_pool_capacity)) {
        size_t reserve = (p->field_data_pool_capacity == 0 && required < CSV_FIELD_DATA_POOL_INITIAL)
                         ? CSV_FIELD_DATA_POOL_INITIAL : required;
        csv_error_t err = ensure_capacity_relocate_fields(&p->field_data_pool,
                                                          &p->field_data_pool_capacity, reserve, p);
        if (sonicsv_unlikely(err != CSV_OK)) return err;
    }
    return CSV_OK;
}

// Append to field_data_pool.
static sonicsv_force_inline csv_error_t csv_pool_append(csv_parser_t *p, const char *s, size_t n) {
    csv_error_t err = csv_pool_reserve(p, n);
    if (sonicsv_unlikely(err != CSV_OK)) return err;
    memcpy(p->field_data_pool + p->field_data_pool_size, s, n);
    p->field_data_pool_size += n;
    return CSV_OK;
}

// Unescape a quoted field containing `""` pairs into field_data_pool.
// `q` is the first quote inside the content and is known to start a pair.
// On success *out_data/*out_size describe the unescaped content and *out_close
// is the closing quote.
//
// One pass: after the prefix up to the first pair, the content is copied a
// vector at a time. A vector without a quote is copied whole; at a quote the
// copy keeps the bytes before it and either drops one quote of a pair or stops
// at the closing quote. Searching for each pair and appending the segments one
// by one costs a call per segment, which dominates on text with many pairs.
#define CSV_UNESCAPE_STAGE 4096
#define CSV_UNESCAPE_SLACK 32
static csv_error_t csv_fast_unescape(csv_parser_t *p, const csv_fast_ctx_t *c,
                                     const char *content, const char *q,
                                     const char **out_data, size_t *out_size,
                                     const char **out_close) {
    const char *const end = c->end;
    const char quote = c->quote;
    const size_t max_field = c->max_field;
    const size_t pool_start = p->field_data_pool_size;
    csv_error_t err;

    // Prefix, keeping one quote of the first pair.
    size_t k = (size_t)(q + 1 - content);
    if (sonicsv_unlikely(k > max_field)) return CSV_FAST_BAIL;  // let the state machine report the oversize field
    if ((err = csv_pool_reserve(p, k + CSV_UNESCAPE_STAGE + CSV_UNESCAPE_SLACK)) != CSV_OK) return err;
    memcpy(p->field_data_pool + pool_start, content, k);
    const char *s = q + 2;
#if defined(HAVE_NEON)
    const uint8x16_t vq = vdupq_n_u8((uint8_t)quote);
#elif defined(HAVE_SSE4_2)
    const __m128i vq = _mm_set1_epi8(quote);
#else
    const uint64_t bq = SWAR_BROADCAST(quote);
#endif

    for (;;) {
        // A stage copies at most CSV_UNESCAPE_STAGE input bytes (plus one
        // vector of overshoot in the output), so one reservation covers it.
        if ((err = csv_pool_reserve(p, k + CSV_UNESCAPE_STAGE + CSV_UNESCAPE_SLACK)) != CSV_OK) return err;
        char *const dst = p->field_data_pool + pool_start;
        const char *const stage_end = (size_t)(end - s) > CSV_UNESCAPE_STAGE ? s + CSV_UNESCAPE_STAGE : end;
        size_t i;
#if defined(HAVE_NEON)
        while ((size_t)(stage_end - s) >= 16) {
            const uint8x16_t v = vld1q_u8((const uint8_t *)s);
            vst1q_u8((uint8_t *)(dst + k), v);
            uint64_t m = vget_lane_u64(vreinterpret_u64_u8(vshrn_n_u16(vreinterpretq_u16_u8(vceqq_u8(v, vq)), 4)), 0);
            if (sonicsv_likely(!m)) { s += 16; k += 16; continue; }
#if SONICSV_BIG_ENDIAN
            m = csv_bswap64(m);
#endif
            i = (size_t)sonicsv_ctz64(m) >> 2;
#elif defined(HAVE_SSE4_2)
        while ((size_t)(stage_end - s) >= 16) {
            const __m128i v = _mm_loadu_si128((const __m128i *)(const void *)s);
            _mm_storeu_si128((__m128i *)(void *)(dst + k), v);
            const uint32_t m = (uint32_t)_mm_movemask_epi8(_mm_cmpeq_epi8(v, vq));
            if (sonicsv_likely(!m)) { s += 16; k += 16; continue; }
            i = (size_t)sonicsv_ctz64((uint64_t)m);
#else
        while ((size_t)(stage_end - s) >= 8) {
            uint64_t w;
            memcpy(&w, s, 8);
            memcpy(dst + k, &w, 8);
            const uint64_t x = w ^ bq;
            if (sonicsv_likely(!((x - 0x0101010101010101ull) & ~x & 0x8080808080808080ull))) { s += 8; k += 8; continue; }
            for (i = 0; s[i] != quote; i++) {}
#endif
            // First quote of the vector at s[i]; the bytes before it are copied.
            if (s + i + 1 < end && s[i + 1] == quote) {
                k += i + 1;  // keep one quote of the pair
                s += i + 2;
                if (sonicsv_unlikely(k > max_field)) return CSV_FAST_BAIL;
                continue;
            }
            k += i;
            s += i;
            goto closed;
        }
        if (stage_end != end) continue;  // next stage
        // Fewer bytes than a vector before the end of the buffer.
        for (;;) {
            if (s == end) return CSV_FAST_BAIL;  // unclosed
            if (*s == quote) {
                if (s + 1 < end && s[1] == quote) {
                    dst[k++] = quote;
                    s += 2;
                    if (sonicsv_unlikely(k > max_field)) return CSV_FAST_BAIL;
                    continue;
                }
                goto closed;
            }
            dst[k++] = *s++;
        }
    }
closed:
    p->field_data_pool[pool_start + k] = '\0';  // NUL-terminate like add_field
    p->field_data_pool_size = pool_start + k + 1;
    *out_data = p->field_data_pool + pool_start;
    *out_size = k;
    *out_close = s;
    return CSV_OK;
}

// Parse the quoted field whose opening quote is at c->field_start. `q` is the
// first quote after the opening one (NULL when there is none), found by the
// caller.
static csv_error_t csv_fast_quoted(csv_parser_t *p, csv_fast_ctx_t *c, const char *q) {
    const char *end = c->end;
    const char *open = c->field_start;
    const char *content = open + 1;
    if (sonicsv_unlikely(!q)) return CSV_FAST_BAIL;  // unclosed quote

    const char *data = content;
    size_t size = (size_t)(q - content);
    if (sonicsv_unlikely(q + 1 < end && q[1] == c->quote)) {
        if (!c->double_quote) return CSV_FAST_BAIL;
        csv_error_t err = csv_fast_unescape(p, c, content, q, &data, &size, &q);
        if (err != CSV_OK) return err;
    }

    const char *after = q + 1;
    csv_error_t err;
    if (after == end) {
        if (!c->is_final) return CSV_FAST_BAIL;
        c->row_extra += (size_t)(after - open) - size;
        if ((err = csv_fast_emit_field(p, c, data, size, true)) != CSV_OK) return err;
        if ((err = csv_fast_emit_row(p, c, end)) != CSV_OK) return err;
        c->row_start = c->field_start = end;
        return CSV_OK;
    }
    const char t = *after;
    if (sonicsv_likely(t == c->delim)) {
        c->row_extra += (size_t)(after - open) - size;
        if ((err = csv_fast_emit_field(p, c, data, size, true)) != CSV_OK) return err;
        c->field_start = after + 1;
        return CSV_OK;
    }
    if (t == '\n' || t == '\r') {
        c->row_extra += (size_t)(after - open) - size;
        if ((err = csv_fast_emit_field(p, c, data, size, true)) != CSV_OK) return err;
        if ((err = csv_fast_emit_row(p, c, after)) != CSV_OK) return err;
        csv_fast_next_row(p, c, after);
        return CSV_OK;
    }
    return CSV_FAST_BAIL;  // text after the closing quote: general loop's rules apply
}

// Per-field walker, used for the sub-chunk tail, without SIMD, and by the
// quoted block runner for what its bitmasks do not cover (irregular quoting,
// long fields). It parses one field at a time, searching for that field's end.
// It returns once it has met `max_unquoted` consecutive unquoted fields — the
// input looks quote-free again, where the chunk loop is faster — or at the end
// of the input, or once the cursor reaches `limit` (a field may run past it).
// Like csv_fast_drain, it keeps the cursor and field array in locals and
// leaves anything unusual to csv_fast_quoted / csv_fast_match.
static csv_error_t csv_fast_walk_until(csv_parser_t *p, csv_fast_ctx_t *c, size_t max_unquoted,
                                       const char *limit) {
    const char *end = c->end;
    const char delim = c->delim;
    const char quote = c->quote;
    const size_t max_field = c->max_field;
    const uint32_t features = p->simd_features;
    const char *fs = c->field_start;
    csv_field_t *fields = p->fields;
    size_t nf = p->num_fields;
    size_t cap = p->fields_capacity;
    size_t unquoted = 0;
    csv_error_t err;

    while (fs < limit) {
        const char *term;
        if (*fs == quote) {
            unquoted = 0;
            const char *close = csv_find_single_char(fs + 1, (size_t)(end - fs - 1), quote);
            const char t = (close && close + 1 < end) ? close[1] : quote;
            const size_t size = close ? (size_t)(close - fs - 1) : 0;
            if (sonicsv_unlikely(!(t == delim || t == '\n' || t == '\r') || nf >= cap || size > max_field)) {
                // Escapes, malformed input, end of buffer, growth or an oversize field.
                p->num_fields = nf;
                c->field_start = fs;
                if ((err = csv_fast_quoted(p, c, close)) != CSV_OK) return err;
                fs = c->field_start;
                fields = p->fields;
                nf = p->num_fields;
                cap = p->fields_capacity;
                continue;
            }
            fields[nf].data = fs + 1;
            fields[nf].size = size;
            fields[nf].quoted = true;
            nf++;
            c->row_extra += 2;
            term = close + 1;
        } else {
            if (unquoted++ == max_unquoted) break;
            const char *sep = csv_find_delim_or_newline(fs, (size_t)(end - fs), delim, features);
            if (sonicsv_unlikely(!sep || nf >= cap || (size_t)(sep - fs) > max_field)) {
                p->num_fields = nf;
                c->field_start = fs;
                if (sep) {
                    err = csv_fast_match(p, c, sep);  // grows the field array or reports
                } else {
                    // Last field of the input, without a terminator.
                    if (!c->is_final) return CSV_FAST_BAIL;
                    err = csv_fast_emit_field(p, c, fs, (size_t)(end - fs), false);
                    if (err == CSV_OK) err = csv_fast_emit_row(p, c, end);
                    c->row_start = c->field_start = end;
                }
                if (err != CSV_OK) return err;
                fs = c->field_start;
                fields = p->fields;
                nf = p->num_fields;
                cap = p->fields_capacity;
                continue;
            }
            fields[nf].data = fs;
            fields[nf].size = (size_t)(sep - fs);
            fields[nf].quoted = false;
            nf++;
            term = sep;
        }
        if (sonicsv_likely(*term == delim)) {
            fs = term + 1;
            continue;
        }
        p->num_fields = nf;
        if ((err = csv_fast_emit_row(p, c, term)) != CSV_OK) return err;
        csv_fast_next_row(p, c, term);
        fs = c->field_start;
        nf = 0;
    }
    p->num_fields = nf;
    c->field_start = fs;
    return CSV_OK;
}

// csv_fast_walk_until without a limit.
static csv_error_t csv_fast_walk(csv_parser_t *p, csv_fast_ctx_t *c, size_t max_unquoted) {
    return csv_fast_walk_until(p, c, max_unquoted, c->end);
}

// Consecutive unquoted fields after which the walker hands back to the SIMD
// chunk loop.
#define CSV_FAST_WALK_UNQUOTED_RUN 8

#if defined(HAVE_NEON) || defined(HAVE_SSE4_2)
// ---------------------------------------------------------------------------
// Quoted blocks (SIMD builds).
//
// On input with many quoted fields the walker's cost is per field: a search
// per field and a mispredicted exit from each search. The block runner instead
// classifies 64 bytes at a time, like the quote-free chunk loops. It builds a
// quote bitmask and a separator bitmask (delimiter, CR, LF), derives the
// in-quote mask with a prefix XOR of the quote bits (bit i set when byte i is
// inside quotes) and drains the separators outside quotes. A field that starts
// with a quote is quoted, and its closing quote is the byte before the
// separator that ends it.
//
// The prefix XOR matches the walker's non-strict semantics only when every
// quote is either
//   - an opening quote, preceded by a separator, the start of the run, or a
//     closing quote (the second half of a `""` escape), or
//   - a closing quote, followed by a separator or an opening quote (the first
//     half of a `""` escape).
// A quote inside an unquoted field (a literal byte in non-strict mode) or text
// after a closing quote breaks that rule. The runner checks it for each block
// before touching the block; a block that fails is left to the walker, which
// parses the fields up to the block's end, and the runner restarts behind it.
// The block masks also flag the fields with `""` escapes, which are unescaped
// into field_data_pool.
// ---------------------------------------------------------------------------

// Internal statuses of a block runner (see csv_fast_qblocks_fn). Never escape
// csv_fast_quoted_run.
#define CSV_FAST_RETRY ((csv_error_t)-1001)
#define CSV_FAST_LONG ((csv_error_t)-1002)

// Block size of the runners.
#define CSV_FAST_QBLOCK 64

// Consecutive blocks without quotes after which a runner hands back to the
// quote-free chunk loop. On quote-free data the runner is only about 10%
// slower than the chunk loop, while every switch between the two rescans
// blocks, so the runner stays on through 2 KB without a quote: measured +20%
// on rows with one quoted field every 250 to 1000 bytes, within 2% elsewhere.
#define CSV_FAST_QUIET_BLOCKS 32

// Fields longer than this are cheaper to search for than to classify block by
// block: a runner that meets one hands the next CSV_FAST_QLONG_WALK bytes to
// the walker, doubling that stretch (up to CSV_FAST_QLONG_WALK_MAX) while the
// blocks in between keep meeting long fields.
#define CSV_FAST_QLONG 256
#define CSV_FAST_QLONG_WALK 4096
#define CSV_FAST_QLONG_WALK_MAX (64 * 1024)

#define CSV_QCARRY_SQ 1ull          // the previous byte is a separator or quote
#define CSV_QCARRY_CLOSE 2ull       // the previous byte is a closing quote
#define CSV_QCARRY_ESC 4ull         // the open field has a `""` in an earlier block
#define CSV_QCARRY_QUIET 8ull       // the last block had no quotes and ended outside them
#define CSV_QCARRY_INSIDE (1ull << 63)  // the previous block ended inside quotes

// Hardware carry-less multiply (PMULL on ARM64 / PCLMULQDQ on x86_64) computes
// 64-bit prefix XOR in a single instruction. Note: Apple Clang can omit
// __ARM_FEATURE_AES under -march=native on Apple Silicon even though all Apple
// Silicon CPUs support PMULL; SONICSV_PMULL_TARGET enables it explicitly there.
#if defined(HAVE_NEON) && (defined(__ARM_FEATURE_AES) || defined(__ARM_FEATURE_CRYPTO))
#  define SONICSV_HAVE_PMULL 1
#  define SONICSV_PMULL_TARGET
#elif defined(HAVE_NEON) && defined(__APPLE__) && (defined(__aarch64__) || defined(__arm64__)) && \
      (defined(__GNUC__) || defined(__clang__))
#  define SONICSV_HAVE_PMULL 1
#  define SONICSV_PMULL_TARGET SONICSV_TARGET("aes")
#else
#  define SONICSV_HAVE_PMULL 0
#  define SONICSV_PMULL_TARGET
#endif

static sonicsv_always_inline uint64_t csv_prefix_xor64_sw(uint64_t x) {
    x ^= x << 1;
    x ^= x << 2;
    x ^= x << 4;
    x ^= x << 8;
    x ^= x << 16;
    x ^= x << 32;
    return x;
}

// Prefix XOR: bit i of the result is the XOR of bits 0..i of x. Applied to a
// quote bitmask it marks the bytes from each opening quote up to (excluding)
// its closing quote. Carry-less multiplication by all ones computes it in one
// instruction where available.
static sonicsv_always_inline uint64_t csv_prefix_xor64(uint64_t x) {
#if defined(HAVE_NEON) && (defined(__ARM_FEATURE_AES) || defined(__ARM_FEATURE_CRYPTO))
    return vgetq_lane_u64(vreinterpretq_u64_p128(vmull_p64((poly64_t)x, (poly64_t)~0ull)), 0);
#elif (defined(__x86_64__) || defined(_M_X64)) && defined(__PCLMUL__)
    return (uint64_t)_mm_cvtsi128_si64(
        _mm_clmulepi64_si128(_mm_cvtsi64_si128((long long)x), _mm_set1_epi8(-1), 0x00));
#else
    return csv_prefix_xor64_sw(x);
#endif
}

// Out-of-line pieces of the block drain (unescaping, row delivery, field array
// growth): keeping them out of the loop leaves its cursors in registers.

// Unescape quoted field content `f` already known to be well formed (every
// quote in it is one half of a `""` pair) into field_data_pool, NUL-terminated
// like add_field, and point `f` at the copy. p->num_fields must cover the
// fields of the current row, which a pool relocation updates.
//
// Fields that reach it are short (longer ones go to the walker), so a byte
// loop that never branches on the data beats searching for the pairs: it
// copies every byte and advances the output past all but the second quote of
// each pair.
static sonicsv_noinline csv_error_t csv_fast_unescape_pairs(csv_parser_t *p, csv_field_t *f, char quote) {
    const char *s = f->data;
    const size_t n = f->size;
    csv_error_t err = csv_pool_reserve(p, n + 1);
    if (sonicsv_unlikely(err != CSV_OK)) return err;
    char *const dst = p->field_data_pool + p->field_data_pool_size;
    size_t k = 0;
    unsigned drop = 0;  // 1 after the first quote of a pair
    for (size_t i = 0; i < n; i++) {
        const unsigned is_quote = s[i] == quote;
        dst[k] = s[i];
        k += !(is_quote & drop);
        drop ^= is_quote;
    }
    dst[k] = '\0';
    f->data = dst;
    f->size = k;
    p->field_data_pool_size += k + 1;
    return CSV_OK;
}

// Deliver the row ending at `term` and step past the terminator.
static sonicsv_noinline csv_error_t csv_fast_qrow_end(csv_parser_t *p, csv_fast_ctx_t *c, const char *term) {
    csv_error_t err = csv_fast_emit_row(p, c, term);
    if (err == CSV_OK) csv_fast_next_row(p, c, term);
    return err;
}

// Grow p->fields to at least n entries.
static sonicsv_noinline csv_error_t csv_fast_qgrow(csv_parser_t *p, size_t n) {
    return ensure_capacity((void**)&p->fields, &p->fields_capacity, n, sizeof(csv_field_t), p);
}

// A block runner parses blocks from c->field_start and stores its state back
// into the parser/context when it stops. It returns
//   - CSV_OK once the input is quote-free again (the chunk loop is faster
//     there) and the field cursor is past `chunk`,
//   - CSV_FAST_RETRY when the walker should take over up to *walk_to: at a
//     block that breaks the prefix-XOR rules, and for the sub-block tail
//     (*walk_to = c->end),
//   - CSV_FAST_LONG at a field longer than CSV_FAST_QLONG; *walk_to is the
//     first block not parsed.
typedef csv_error_t (*csv_fast_qblocks_fn)(csv_parser_t *p, csv_fast_ctx_t *c, const char *chunk,
                                           const char **walk_to);

// Entry point from a chunk loop whose chunk at `chunk` contains a quote. It
// returns with the field cursor past `chunk`, so the chunk loop never meets
// the same quote twice.
static csv_error_t csv_fast_quoted_run(csv_parser_t *p, csv_fast_ctx_t *c, csv_fast_qblocks_fn blocks,
                                       const char *chunk) {
    // Without `""` escapes a quote pair inside a field means a bail; the
    // walker finds it directly.
    if (!c->double_quote) return csv_fast_walk(p, c, CSV_FAST_WALK_UNQUOTED_RUN);
    size_t long_walk = CSV_FAST_QLONG_WALK;
    for (;;) {
        const char *from = c->field_start;
        const char *walk_to;
        csv_error_t err = blocks(p, c, chunk, &walk_to);
        if (err == CSV_FAST_LONG) {
            if ((size_t)(c->field_start - from) > CSV_FAST_QLONG_WALK) long_walk = CSV_FAST_QLONG_WALK;
            walk_to = (size_t)(c->end - walk_to) > long_walk ? walk_to + long_walk : c->end;
            if (long_walk < CSV_FAST_QLONG_WALK_MAX) long_walk *= 2;
        } else if (err != CSV_FAST_RETRY) {
            return err;
        }
        if (walk_to == c->end) return csv_fast_walk(p, c, SIZE_MAX);
        err = csv_fast_walk_until(p, c, CSV_FAST_WALK_UNQUOTED_RUN, walk_to);
        if (err != CSV_OK) return err;
    }
}

// ---------------------------------------------------------------------------
// Shared 2-stage L1-resident SIMD batch engine (NEON, SSE4.2, AVX, AVX2, AVX-512).
//
// On both AArch64 (AAPCS64) and x86_64 (SysV & Win64), wide SIMD registers
// (NEON Q0..Q31, YMM0..YMM15, ZMM0..ZMM31) are caller-saved: calling the user's
// row_callback inside the 64-byte SIMD loop forces vector constants to spill
// and reload on every block and (on x86_64) emits `vzeroupper` on every row.
//
// Separating Stage 1 (pure leaf SIMD scan of up to 4 KB into a stack buffer of
// bitmasks) from Stage 2 (scalar field extraction + row delivery with zero SIMD
// registers live) eliminates vector spills, shrinks `vzeroupper` to once per
// 4 KB batch, removes per-block quote branches, and skips CR checks on LF-only
// files via optimistic lazy `*term == '\r'` detection.
// ---------------------------------------------------------------------------
#define CSV_SIMD_BATCH 64
#define CSV_SIMD_QBATCH 16

typedef struct {
    uint64_t sep;   // separators outside quotes: (delim | nl) & ~inside
    uint64_t esc;   // second quotes of `""` pairs (plus carried open-field esc in bit 0)
    uint64_t carry; // carry state AFTER this block
} csv_qblk_t;

typedef bool (*csv_scan_batch_fn)(
    const char *pos, size_t nblocks, char delim, char quote,
    uint64_t *out_masks, uint8_t *out_cnts, uint64_t *out_nonempty);

typedef size_t (*csv_find_qblk_fn)(const char *pos, size_t nblocks, char quote);

typedef size_t (*csv_qscan_batch_fn)(
    const char *pos, size_t nblocks, char delim, char quote,
    uint64_t carry_in, unsigned quiet_in, const char *fs_in,
    csv_qblk_t *out, bool *hit_bad);

// Lazy CR extraction from `nl`: every '\r' has its bit set in `nl`, only used
// after a file actually exhibits a '\r'.
static sonicsv_force_inline uint64_t csv_extract_cr(const char *base, uint64_t nl) {
    uint64_t cr = 0;
    if (nl) {
        uint64_t m = nl;
        do {
            const int t = sonicsv_ctz64(m);
            m &= m - 1;
            cr |= (uint64_t)(base[t] == '\r') << t;
        } while (m);
    }
    return cr;
}

// Shared per-block prefix-XOR classification step inside every Stage-1 quoted
// batch scanner (NEON, SSE4.2, AVX, AVX2, AVX-512).
#define CSV_QSCAN_STEP(px_expr) do { \
    const uint64_t prev_sq    = carry & CSV_QCARRY_SQ; \
    const uint64_t prev_close = (carry & CSV_QCARRY_CLOSE) >> 1; \
    const uint64_t px         = (px_expr); \
    const uint64_t inside     = px ^ (uint64_t)((int64_t)carry >> 63); \
    const uint64_t open       = quotes & inside; \
    const uint64_t close      = quotes & ~inside; \
    const uint64_t sq         = seps | quotes; \
    const uint64_t bad        = (open & ~((sq << 1) | prev_sq)) | \
                                (close & ~(sq >> 1) & (UINT64_MAX >> 1)) | \
                                (prev_close & ~sq); \
    if (sonicsv_unlikely(bad)) { \
        *hit_bad = true; \
        return k; \
    } \
    const uint64_t sep_out = seps & ~inside; \
    const uint64_t esc     = (open & ((close << 1) | prev_close)) | ((carry & CSV_QCARRY_ESC) >> 2); \
    uint64_t esc_rem = esc; \
    if (sep_out) { \
        const int last = 63 - sonicsv_clz64(sep_out); \
        esc_rem = (last < 63) ? (esc >> (last + 1)) : 0ull; \
        fs_approx = base + last + 1; \
    } \
    carry = (inside & CSV_QCARRY_INSIDE) | \
            (sq >> 63) * CSV_QCARRY_SQ | \
            (close >> 63) * CSV_QCARRY_CLOSE | \
            ((quotes | (inside >> 63)) == 0) * CSV_QCARRY_QUIET | \
            (esc_rem != 0) * CSV_QCARRY_ESC; \
    out[k].sep   = sep_out; \
    out[k].esc   = esc; \
    out[k].carry = carry; \
    quiet = (carry & CSV_QCARRY_QUIET) ? quiet + 1 : 0; \
    if (quiet >= CSV_FAST_QUIET_BLOCKS) return k + 1; \
} while (0)

// Cold out-of-line helper for quoted blocks containing `""` escapes so the
// common esc==0 Stage-2 loop keeps all cursors and stats in registers.
static sonicsv_noinline sonicsv_cold csv_error_t csv_qblock_esc(
    csv_parser_t *p, csv_fast_ctx_t *c, const char *base, uint64_t mask, uint64_t esc) {
    const char delim = c->delim;
    const char quote = c->quote;
    const char *fs = c->field_start;
    csv_field_t *const fields = p->fields;
    csv_field_t *out = fields + p->num_fields;
    size_t extra = c->row_extra;
    while (mask) {
        const char *const sep = base + sonicsv_ctz64(mask);
        const uint64_t upto = mask ^ (mask - 1);
        mask &= mask - 1;
        const uint64_t field_esc = esc & upto;
        esc &= ~upto;
        if (sonicsv_unlikely(sep < fs)) continue;
        const bool q = (*fs == quote);
        out->data = fs + q;
        out->size = (size_t)(sep - fs) - 2u * (size_t)q;
        out->quoted = q;
        extra += 2u * (size_t)q;
        if (sonicsv_unlikely(field_esc)) {
            p->num_fields = (size_t)(out - fields);
            csv_error_t err = csv_fast_unescape_pairs(p, out, quote);
            if (sonicsv_unlikely(err != CSV_OK)) return err;
            extra += (size_t)(sep - fs) - 2u - out->size;
        }
        out++;
        if (sonicsv_likely(*sep == delim)) {
            fs = sep + 1;
            continue;
        }
        p->num_fields = (size_t)(out - fields);
        c->row_extra = extra;
        csv_error_t err = csv_fast_qrow_end(p, c, sep);
        if (sonicsv_unlikely(err != CSV_OK)) return err;
        fs = c->field_start;
        out = fields;
        extra = 0;
    }
    p->num_fields = (size_t)(out - fields);
    c->field_start = fs;
    c->row_extra = extra;
    return CSV_OK;
}

// Out-of-line cold helpers for the Stage-2 LF-only drainer so the hot loop
// stays tiny with zero register spills.
static sonicsv_noinline sonicsv_cold csv_error_t csv_simd_drain_slow_block(
    csv_parser_t *p, csv_fast_ctx_t *c, csv_fast_blk_t *b, const char *base, uint64_t sep) {
    csv_fast_blk_end(p, c, b);
    csv_error_t err = csv_fast_drain(p, c, base, sep);
    const uint64_t carry = b->cr_carry;
    csv_fast_blk_begin(p, c, b);
    b->cr_carry = carry;
    return err;
}

static sonicsv_noinline sonicsv_cold csv_error_t csv_simd_drain_row_oversize(
    csv_parser_t *p, csv_fast_ctx_t *c, csv_field_t *row, size_t n,
    const char *row_start, const char *term) {
    memmove(p->fields, row, n * sizeof(csv_field_t));
    p->num_fields = n;
    c->row_start = row_start;
    return csv_fast_emit_row(p, c, term);
}

static sonicsv_noinline sonicsv_cold csv_error_t csv_simd_drain_cr_bail(
    csv_parser_t *p, csv_fast_ctx_t *c, csv_fast_blk_t *b,
    const char *base, const char *term, int t, uint64_t sep, uint64_t nl) {
    csv_fast_next_row(p, c, term);
    b->row_first = 0;
    b->nf = 0;
    b->fs = c->field_start;
    b->row_start = c->row_start;
    b->cr_carry = (t == 63) ? 1ull : 0ull;
    if (c->field_start < base + 64) {
        const unsigned shift = (unsigned)(c->field_start - base);
        const uint64_t rem_mask = ~0ull << shift;
        const uint64_t rem_sep = sep & rem_mask;
        const uint64_t rem_nl  = nl & rem_mask;
        if (rem_sep) {
            const uint64_t rem_cr = rem_nl ? csv_extract_cr(base, rem_nl) : 0ull;
            return csv_fast_block(p, c, b, base, rem_sep, rem_nl, rem_cr);
        }
    }
    return CSV_OK;
}

// Stage-2 LF-only drainer body. Instantiated per target ISA feature set
// (default on ARM64, popcnt on SSE4.2/AVX, popcnt+bmi on AVX2/AVX-512) with
// NO vector registers live so callbacks never spill vectors or emit vzeroupper.
#define CSV_SIMD_LF_PROCESS_BLOCK(k_idx) do { \
    const size_t k = (k_idx); \
    const uint64_t dm = masks[2 * k]; \
    uint64_t nl = masks[2 * k + 1]; \
    const uint64_t sep = dm | nl; \
    const char *const base = pos + k * 64; \
    const unsigned first = (unsigned)sonicsv_ctz64(sep); \
    if (sonicsv_unlikely(nf + CSV_FAST_BLOCK_SLOTS > limit)) { \
        if (row_first > 0) { \
            const size_t rem = nf - row_first; \
            if (rem) memmove(fields, fields + row_first, rem * sizeof(csv_field_t)); \
            row_first = 0; \
            nf = rem; \
        } \
    } \
    if (sonicsv_unlikely(nf + CSV_FAST_BLOCK_SLOTS > limit || \
                         (size_t)(base + first - fs) > max_field)) { \
        p->stats.total_rows_parsed = rows; \
        p->stats.total_fields_parsed = total_fields; \
        p->sum_field_size += sum_sz - p->sum_row_size; \
        p->sum_row_size = sum_sz; \
        c->row_extra = row_extra; \
        b->fields = fields; \
        b->limit = limit; \
        b->row_first = row_first; \
        b->nf = nf; \
        b->fs = fs; \
        b->row_start = row_start; \
        csv_error_t err = csv_simd_drain_slow_block(p, c, b, base, sep); \
        if (sonicsv_unlikely(err != CSV_OK)) return err; \
        fields = b->fields; \
        limit = b->limit; \
        row_first = b->row_first; \
        nf = b->nf; \
        fs = b->fs; \
        row_start = b->row_start; \
        rows = p->stats.total_rows_parsed; \
        total_fields = p->stats.total_fields_parsed; \
        sum_sz = p->sum_row_size; \
        row_extra = c->row_extra; \
        pool_dirty = (p->field_data_pool_size != 0); \
        continue; \
    } \
    csv_field_t *out = fields + nf; \
    const char *start = fs; \
    uint64_t m = sep; \
    if (m & (m - 1)) { \
        do { \
            const char *s0 = base + sonicsv_ctz64(m); m &= m - 1; \
            out[0].data = start; out[0].size = (size_t)(s0 - start); out[0].quoted = false; \
            start = s0 + 1; \
            const char *s1 = base + sonicsv_ctz64(m | (1ull << 63)); m &= m - 1; \
            out[1].data = start; out[1].size = (size_t)(s1 - start); out[1].quoted = false; \
            start = s1 + 1; \
            const char *s2 = base + sonicsv_ctz64(m | (1ull << 63)); m &= m - 1; \
            out[2].data = start; out[2].size = (size_t)(s2 - start); out[2].quoted = false; \
            start = s2 + 1; \
            const char *s3 = base + sonicsv_ctz64(m | (1ull << 63)); m &= m - 1; \
            out[3].data = start; out[3].size = (size_t)(s3 - start); out[3].quoted = false; \
            start = s3 + 1; \
            const char *s4 = base + sonicsv_ctz64(m | (1ull << 63)); m &= m - 1; \
            out[4].data = start; out[4].size = (size_t)(s4 - start); out[4].quoted = false; \
            start = s4 + 1; \
            const char *s5 = base + sonicsv_ctz64(m | (1ull << 63)); m &= m - 1; \
            out[5].data = start; out[5].size = (size_t)(s5 - start); out[5].quoted = false; \
            start = s5 + 1; \
            out += 6; \
        } while (m); \
    } else { \
        out->data = start; \
        out->size = (size_t)(base + first - start); \
        out->quoted = false; \
    } \
    const size_t blk_first = nf; \
    nf += (size_t)cnts[k]; \
    fs = base + 64 - sonicsv_clz64(sep); \
    while (nl) { \
        const int t = sonicsv_ctz64(nl); \
        nl &= nl - 1; \
        const char *const term = base + t; \
        const size_t row_end = (sep >> t) == 1ull \
            ? nf \
            : blk_first + (size_t)csv_popcount64(sep & ((2ull << t) - 1)); \
        const size_t n = row_end - row_first; \
        const size_t row_size = (size_t)(term - row_start) - (n - 1) - row_extra; \
        if (sonicsv_unlikely(row_size > max_row)) { \
            p->stats.total_rows_parsed = rows; \
            p->stats.total_fields_parsed = total_fields; \
            p->sum_field_size += sum_sz - p->sum_row_size; \
            p->sum_row_size = sum_sz; \
            c->row_extra = row_extra; \
            return csv_simd_drain_row_oversize(p, c, fields + row_first, n, row_start, term); \
        } \
        row_extra = 0; \
        csv_field_t *const row_ptr = fields + row_first; \
        if (!(ignore_empty && n == 1 && row_ptr[0].size == 0 && !row_ptr[0].quoted)) { \
            rows++; \
            total_fields += n; \
            sum_sz += row_size; \
            if (cb) { \
                csv_row_t r; \
                r.fields = row_ptr; \
                r.num_fields = n; \
                r.row_number = rows; \
                r.byte_offset = base_offset + (uint64_t)(row_start - buf_start); \
                r.worker = 0; \
                cb(&r, ud); \
            } \
            if (sonicsv_unlikely(pool_dirty)) { \
                p->field_data_pool_size = 0; \
                pool_dirty = false; \
            } \
        } \
        if (sonicsv_unlikely(*term == '\r')) { \
            *seen_cr = true; \
            p->stats.total_rows_parsed = rows; \
            p->stats.total_fields_parsed = total_fields; \
            p->sum_field_size += sum_sz - p->sum_row_size; \
            p->sum_row_size = sum_sz; \
            c->row_extra = 0; \
            b->fields = fields; \
            b->limit = limit; \
            csv_error_t err = csv_simd_drain_cr_bail(p, c, b, base, term, t, sep, nl); \
            if (sonicsv_unlikely(err != CSV_OK)) return err; \
            *done_out = k + 1; \
            return CSV_OK; \
        } \
        row_first = row_end; \
        row_start = term + 1; \
    } \
} while (0)

#define CSV_DEFINE_DRAIN_LF(SUFFIX, TARGET_ATTR) \
TARGET_ATTR \
static sonicsv_noinline sonicsv_hot csv_error_t csv_##SUFFIX##_drain_lf_dense( \
    csv_parser_t *p, csv_fast_ctx_t *c, csv_fast_blk_t *b, \
    const char *pos, size_t limit_blk, \
    const uint64_t *masks, const uint8_t *cnts, \
    bool *seen_cr, size_t *done_out) { \
    const size_t max_field = c->max_field; \
    const size_t max_row = c->max_row; \
    const bool ignore_empty = p->options.ignore_empty_lines; \
    const csv_row_callback_t cb = p->row_callback; \
    void *const ud = p->row_callback_data; \
    const uint64_t base_offset = c->base_offset; \
    const char *const buf_start = c->buf; \
    csv_field_t *fields = b->fields; \
    size_t limit = b->limit; \
    size_t row_first = b->row_first; \
    size_t nf = b->nf; \
    const char *fs = b->fs; \
    const char *row_start = b->row_start; \
    uint64_t rows = p->stats.total_rows_parsed; \
    uint64_t total_fields = p->stats.total_fields_parsed; \
    uint64_t sum_sz = p->sum_row_size; \
    size_t row_extra = c->row_extra; \
    bool pool_dirty = (p->field_data_pool_size != 0); \
    for (size_t idx = 0; idx < limit_blk; idx++) { \
        CSV_SIMD_LF_PROCESS_BLOCK(idx); \
    } \
    p->stats.total_rows_parsed = rows; \
    p->stats.total_fields_parsed = total_fields; \
    p->sum_field_size += sum_sz - p->sum_row_size; \
    p->sum_row_size = sum_sz; \
    c->row_extra = row_extra; \
    b->fields = fields; \
    b->limit = limit; \
    b->row_first = row_first; \
    b->nf = nf; \
    b->fs = fs; \
    b->row_start = row_start; \
    *done_out = limit_blk; \
    return CSV_OK; \
} \
TARGET_ATTR \
static sonicsv_noinline sonicsv_hot csv_error_t csv_##SUFFIX##_drain_lf_sparse( \
    csv_parser_t *p, csv_fast_ctx_t *c, csv_fast_blk_t *b, \
    const char *pos, size_t limit_blk, uint64_t nonempty, \
    const uint64_t *masks, const uint8_t *cnts, \
    bool *seen_cr, size_t *done_out) { \
    const size_t max_field = c->max_field; \
    const size_t max_row = c->max_row; \
    const bool ignore_empty = p->options.ignore_empty_lines; \
    const csv_row_callback_t cb = p->row_callback; \
    void *const ud = p->row_callback_data; \
    const uint64_t base_offset = c->base_offset; \
    const char *const buf_start = c->buf; \
    csv_field_t *fields = b->fields; \
    size_t limit = b->limit; \
    size_t row_first = b->row_first; \
    size_t nf = b->nf; \
    const char *fs = b->fs; \
    const char *row_start = b->row_start; \
    uint64_t rows = p->stats.total_rows_parsed; \
    uint64_t total_fields = p->stats.total_fields_parsed; \
    uint64_t sum_sz = p->sum_row_size; \
    size_t row_extra = c->row_extra; \
    bool pool_dirty = (p->field_data_pool_size != 0); \
    if (sonicsv_unlikely(limit_blk < CSV_SIMD_BATCH)) { \
        nonempty &= (1ull << limit_blk) - 1; \
    } \
    while (nonempty) { \
        const size_t idx = (size_t)sonicsv_ctz64(nonempty); \
        nonempty &= nonempty - 1; \
        CSV_SIMD_LF_PROCESS_BLOCK(idx); \
    } \
    p->stats.total_rows_parsed = rows; \
    p->stats.total_fields_parsed = total_fields; \
    p->sum_field_size += sum_sz - p->sum_row_size; \
    p->sum_row_size = sum_sz; \
    c->row_extra = row_extra; \
    b->fields = fields; \
    b->limit = limit; \
    b->row_first = row_first; \
    b->nf = nf; \
    b->fs = fs; \
    b->row_start = row_start; \
    *done_out = limit_blk; \
    return CSV_OK; \
}

#define CSV_QDRIVER_COMMIT() do { \
    p->stats.total_rows_parsed = rows; \
    p->stats.total_fields_parsed = total_fields; \
    p->sum_field_size += sum_sz - p->sum_row_size; \
    p->sum_row_size = sum_sz; \
    p->num_fields = nf; \
    c->field_start = fs; \
    c->row_start = row_start; \
    c->row_extra = extra; \
} while (0)

#define CSV_DEFINE_QBLOCKS_DRIVER(NAME, TARGET_ATTR) \
TARGET_ATTR \
static sonicsv_noinline sonicsv_hot csv_error_t NAME( \
    csv_parser_t *p, csv_fast_ctx_t *c, const char *chunk, const char **walk_to, \
    csv_qscan_batch_fn qscan) { \
    const char *const end = c->end; \
    const char delim = c->delim; \
    const char quote = c->quote; \
    const size_t max_field = c->max_field; \
    const size_t max_row = c->max_row; \
    const bool ignore_empty = p->options.ignore_empty_lines; \
    const csv_row_callback_t cb = p->row_callback; \
    void *const ud = p->row_callback_data; \
    const uint64_t base_offset = c->base_offset; \
    const char *const buf_start = c->buf; \
    const char *fs = c->field_start; \
    const char *row_start = c->row_start; \
    csv_field_t *fields = p->fields; \
    size_t nf = p->num_fields; \
    size_t cap = p->fields_capacity; \
    size_t extra = c->row_extra; \
    uint64_t carry = CSV_QCARRY_SQ; \
    uint64_t rows = p->stats.total_rows_parsed; \
    uint64_t total_fields = p->stats.total_fields_parsed; \
    uint64_t sum_sz = p->sum_row_size; \
    bool pool_dirty = (p->field_data_pool_size != 0); \
    const char *pos = fs; \
    unsigned quiet = 0; \
    *walk_to = end; \
    csv_qblk_t batch[CSV_SIMD_QBATCH]; \
    while (pos + CSV_FAST_QBLOCK <= end) { \
        if (sonicsv_unlikely(pos - fs > CSV_FAST_QLONG)) { \
            CSV_QDRIVER_COMMIT(); \
            *walk_to = pos; \
            return CSV_FAST_LONG; \
        } \
        size_t nblocks = (size_t)(end - pos) >> 6; \
        if (nblocks > CSV_SIMD_QBATCH) nblocks = CSV_SIMD_QBATCH; \
        bool hit_bad = false; \
        const size_t scanned = qscan( \
            pos, nblocks, delim, quote, carry, quiet, fs, batch, &hit_bad); \
        for (size_t k = 0; k < scanned; k++) { \
            const char *const base = pos + k * 64; \
            if (sonicsv_unlikely(base - fs > CSV_FAST_QLONG)) { \
                CSV_QDRIVER_COMMIT(); \
                *walk_to = base; \
                return CSV_FAST_LONG; \
            } \
            if (sonicsv_unlikely((size_t)(base + CSV_FAST_QBLOCK - fs) > max_field)) { \
                CSV_QDRIVER_COMMIT(); \
                *walk_to = base + CSV_FAST_QBLOCK; \
                return CSV_FAST_RETRY; \
            } \
            if (sonicsv_unlikely(nf + CSV_FAST_QBLOCK > cap)) { \
                if (csv_fast_qgrow(p, nf + CSV_FAST_QBLOCK) != CSV_OK) { \
                    CSV_QDRIVER_COMMIT(); \
                    *walk_to = base + CSV_FAST_QBLOCK; \
                    return CSV_FAST_RETRY; \
                } \
                fields = p->fields; \
                cap = p->fields_capacity; \
            } \
            uint64_t mask = batch[k].sep; \
            const uint64_t esc = batch[k].esc; \
            if (mask) { \
                if (sonicsv_likely(esc == 0)) { \
                    csv_field_t *out = fields + nf; \
                    do { \
                        const char *const sep = base + sonicsv_ctz64(mask); \
                        mask &= mask - 1; \
                        if (sonicsv_unlikely(sep < fs)) continue; \
                        const bool q = (*fs == quote); \
                        out->data = fs + q; \
                        out->size = (size_t)(sep - fs) - 2u * (size_t)q; \
                        out->quoted = q; \
                        out++; \
                        extra += 2u * (size_t)q; \
                        if (sonicsv_likely(*sep == delim)) { \
                            fs = sep + 1; \
                            continue; \
                        } \
                        const size_t row_nf = (size_t)(out - fields); \
                        const size_t row_size = (size_t)(sep - row_start) - (row_nf - 1) - extra; \
                        extra = 0; \
                        if (sonicsv_unlikely(row_size > max_row)) { \
                            nf = row_nf; \
                            CSV_QDRIVER_COMMIT(); \
                            return report_error(p, CSV_ERROR_ROW_TOO_LARGE, "Row size exceeds max_row_size"); \
                        } \
                        if (!(ignore_empty && row_nf == 1 && fields[0].size == 0 && !fields[0].quoted)) { \
                            rows++; \
                            total_fields += row_nf; \
                            sum_sz += row_size; \
                            if (cb) { \
                                csv_row_t r; \
                                r.fields = fields; \
                                r.num_fields = row_nf; \
                                r.row_number = rows; \
                                r.byte_offset = base_offset + (uint64_t)(row_start - buf_start); \
                                r.worker = 0; \
                                cb(&r, ud); \
                            } \
                            if (sonicsv_unlikely(pool_dirty)) { \
                                p->field_data_pool_size = 0; \
                                pool_dirty = false; \
                            } \
                        } \
                        const char *next = sep + 1; \
                        if (sonicsv_unlikely(*sep == '\r')) { \
                            if (next < end) { \
                                if (*next == '\n') next++; \
                            } else if (!c->is_final) { \
                                p->pending_lf_skip = true; \
                            } \
                        } \
                        row_start = next; \
                        fs = next; \
                        out = fields; \
                    } while (mask); \
                    nf = (size_t)(out - fields); \
                } else { \
                    CSV_QDRIVER_COMMIT(); \
                    csv_error_t err = csv_qblock_esc(p, c, base, mask, esc); \
                    if (sonicsv_unlikely(err != CSV_OK)) return err; \
                    nf = p->num_fields; \
                    fs = c->field_start; \
                    row_start = c->row_start; \
                    extra = c->row_extra; \
                    rows = p->stats.total_rows_parsed; \
                    total_fields = p->stats.total_fields_parsed; \
                    sum_sz = p->sum_row_size; \
                    pool_dirty = (p->field_data_pool_size != 0); \
                } \
            } \
            carry = batch[k].carry; \
            quiet = (carry & CSV_QCARRY_QUIET) ? quiet + 1 : 0; \
            if (quiet >= CSV_FAST_QUIET_BLOCKS && fs > chunk) { \
                CSV_QDRIVER_COMMIT(); \
                return CSV_OK; \
            } \
        } \
        pos += scanned * 64; \
        if (hit_bad) { \
            CSV_QDRIVER_COMMIT(); \
            *walk_to = pos + CSV_FAST_QBLOCK; \
            return CSV_FAST_RETRY; \
        } \
    } \
    CSV_QDRIVER_COMMIT(); \
    return CSV_FAST_RETRY; \
}
#endif  // HAVE_NEON || HAVE_SSE4_2

// The SIMD loops below classify 64-byte blocks and hand quote-free ones to
// Stage-2 drainers / csv_fast_block.

#ifdef HAVE_NEON
// NEON has no PMOVMSKB. These turn 0x00/0xFF compare results for a 64-byte
// block (four 16-byte vectors) into a 64-bit mask with bit i for byte i: keep
// one weight bit per byte, then pairwise adds fold each group of 8 bytes into
// one. Two masks share the last fold.
static sonicsv_force_inline uint8x16_t csv_neon_fold32_w(uint8x16_t c0, uint8x16_t c1,
                                                         uint8x16_t c2, uint8x16_t c3,
                                                         uint8x16_t w) {
    return vpaddq_u8(vpaddq_u8(vandq_u8(c0, w), vandq_u8(c1, w)),
                     vpaddq_u8(vandq_u8(c2, w), vandq_u8(c3, w)));  // 4 bytes per input vector
}

static sonicsv_force_inline uint64_t csv_neon_lane64(uint8x16_t v, const int lane) {
    uint64_t m = lane ? vgetq_lane_u64(vreinterpretq_u64_u8(v), 1)
                      : vgetq_lane_u64(vreinterpretq_u64_u8(v), 0);
#if SONICSV_BIG_ENDIAN
    m = csv_bswap64(m);
#endif
    return m;
}

static sonicsv_noinline sonicsv_hot bool csv_neon_scan_batch(
    const char *pos, size_t nblocks, char delim, char quote,
    uint64_t *out_masks, uint8_t *out_cnts, uint64_t *out_nonempty) {
    static const uint8_t crlf_tbl[16] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0, 0, 0xFF, 0, 0};
    static const uint8_t weights_tbl[16] = {1, 2, 4, 8, 16, 32, 64, 128,
                                            1, 2, 4, 8, 16, 32, 64, 128};
    const uint8x16_t v_delim = vdupq_n_u8((uint8_t)delim);
    const uint8x16_t v_quote = vdupq_n_u8((uint8_t)quote);
    const uint8x16_t v_crlf  = vld1q_u8(crlf_tbl);
    const uint8x16_t v_w     = vld1q_u8(weights_tbl);
    uint8x16_t any_q0 = vdupq_n_u8(0), any_q1 = vdupq_n_u8(0);
    size_t k = 0;

    // 128 bytes (2x 64-byte blocks) per iteration for 4-wide NEON ILP.
    for (; k + 1 < nblocks; k += 2) {
        const uint8_t *p = (const uint8_t *)(pos + k * 64);
        const uint8x16_t c0 = vld1q_u8(p);
        const uint8x16_t c1 = vld1q_u8(p + 16);
        const uint8x16_t c2 = vld1q_u8(p + 32);
        const uint8x16_t c3 = vld1q_u8(p + 48);
        const uint8x16_t d0 = vceqq_u8(c0, v_delim), d1 = vceqq_u8(c1, v_delim);
        const uint8x16_t d2 = vceqq_u8(c2, v_delim), d3 = vceqq_u8(c3, v_delim);
        const uint8x16_t n0 = vqtbl1q_u8(v_crlf, c0), n1 = vqtbl1q_u8(v_crlf, c1);
        const uint8x16_t n2 = vqtbl1q_u8(v_crlf, c2), n3 = vqtbl1q_u8(v_crlf, c3);
        any_q0 = vorrq_u8(any_q0, vorrq_u8(vorrq_u8(vceqq_u8(c0, v_quote), vceqq_u8(c1, v_quote)),
                                           vorrq_u8(vceqq_u8(c2, v_quote), vceqq_u8(c3, v_quote))));
        const uint8x16_t f0 = vpaddq_u8(csv_neon_fold32_w(d0, d1, d2, d3, v_w),
                                        csv_neon_fold32_w(n0, n1, n2, n3, v_w));
        vst1q_u64(out_masks + 2 * k, vreinterpretq_u64_u8(f0));

        const uint8x16_t e0 = vld1q_u8(p + 64);
        const uint8x16_t e1 = vld1q_u8(p + 80);
        const uint8x16_t e2 = vld1q_u8(p + 96);
        const uint8x16_t e3 = vld1q_u8(p + 112);
        const uint8x16_t ed0 = vceqq_u8(e0, v_delim), ed1 = vceqq_u8(e1, v_delim);
        const uint8x16_t ed2 = vceqq_u8(e2, v_delim), ed3 = vceqq_u8(e3, v_delim);
        const uint8x16_t en0 = vqtbl1q_u8(v_crlf, e0), en1 = vqtbl1q_u8(v_crlf, e1);
        const uint8x16_t en2 = vqtbl1q_u8(v_crlf, e2), en3 = vqtbl1q_u8(v_crlf, e3);
        any_q1 = vorrq_u8(any_q1, vorrq_u8(vorrq_u8(vceqq_u8(e0, v_quote), vceqq_u8(e1, v_quote)),
                                           vorrq_u8(vceqq_u8(e2, v_quote), vceqq_u8(e3, v_quote))));
        const uint8x16_t f1 = vpaddq_u8(csv_neon_fold32_w(ed0, ed1, ed2, ed3, v_w),
                                        csv_neon_fold32_w(en0, en1, en2, en3, v_w));
        vst1q_u64(out_masks + 2 * k + 2, vreinterpretq_u64_u8(f1));

        const uint8x8_t sep0 = vorr_u8(vget_low_u8(f0), vget_high_u8(f0));
        const uint8x8_t sep1 = vorr_u8(vget_low_u8(f1), vget_high_u8(f1));
        uint8x16_t pc = vcntq_u8(vcombine_u8(sep0, sep1));
        pc = vpaddq_u8(pc, pc);
        pc = vpaddq_u8(pc, pc);
        pc = vpaddq_u8(pc, pc);
        out_cnts[k]     = vgetq_lane_u8(pc, 0);
        out_cnts[k + 1] = vgetq_lane_u8(pc, 1);
    }
    if (k < nblocks) {
        const uint8_t *p = (const uint8_t *)(pos + k * 64);
        const uint8x16_t c0 = vld1q_u8(p);
        const uint8x16_t c1 = vld1q_u8(p + 16);
        const uint8x16_t c2 = vld1q_u8(p + 32);
        const uint8x16_t c3 = vld1q_u8(p + 48);
        const uint8x16_t d0 = vceqq_u8(c0, v_delim), d1 = vceqq_u8(c1, v_delim);
        const uint8x16_t d2 = vceqq_u8(c2, v_delim), d3 = vceqq_u8(c3, v_delim);
        const uint8x16_t n0 = vqtbl1q_u8(v_crlf, c0), n1 = vqtbl1q_u8(v_crlf, c1);
        const uint8x16_t n2 = vqtbl1q_u8(v_crlf, c2), n3 = vqtbl1q_u8(v_crlf, c3);
        any_q0 = vorrq_u8(any_q0, vorrq_u8(vorrq_u8(vceqq_u8(c0, v_quote), vceqq_u8(c1, v_quote)),
                                           vorrq_u8(vceqq_u8(c2, v_quote), vceqq_u8(c3, v_quote))));
        const uint8x16_t f0 = vpaddq_u8(csv_neon_fold32_w(d0, d1, d2, d3, v_w),
                                        csv_neon_fold32_w(n0, n1, n2, n3, v_w));
        vst1q_u64(out_masks + 2 * k, vreinterpretq_u64_u8(f0));
        out_cnts[k] = vaddv_u8(vcnt_u8(vorr_u8(vget_low_u8(f0), vget_high_u8(f0))));
    }
    if (sonicsv_unlikely(nblocks < CSV_SIMD_BATCH)) {
        memset(out_cnts + nblocks, 0, CSV_SIMD_BATCH - nblocks);
    }
    const uint8x16_t z = vdupq_n_u8(0);
    const uint8x16_t ne = csv_neon_fold32_w(
        vcgtq_u8(vld1q_u8(out_cnts), z),
        vcgtq_u8(vld1q_u8(out_cnts + 16), z),
        vcgtq_u8(vld1q_u8(out_cnts + 32), z),
        vcgtq_u8(vld1q_u8(out_cnts + 48), z), v_w);
    *out_nonempty = csv_neon_lane64(vpaddq_u8(ne, ne), 0);
    return vmaxvq_u32(vreinterpretq_u32_u8(vorrq_u8(any_q0, any_q1))) != 0;
}

static sonicsv_noinline size_t csv_neon_find_first_quote_block(
    const char *pos, size_t nblocks, char quote) {
    const uint8x16_t v_quote = vdupq_n_u8((uint8_t)quote);
    for (size_t k = 0; k < nblocks; k++) {
        const uint8_t *p = (const uint8_t *)(pos + k * 64);
        const uint8x16_t any = vorrq_u8(
            vorrq_u8(vceqq_u8(vld1q_u8(p), v_quote), vceqq_u8(vld1q_u8(p + 16), v_quote)),
            vorrq_u8(vceqq_u8(vld1q_u8(p + 32), v_quote), vceqq_u8(vld1q_u8(p + 48), v_quote)));
        if (vmaxvq_u32(vreinterpretq_u32_u8(any)) != 0) return k;
    }
    return nblocks;
}

SONICSV_PMULL_TARGET
static sonicsv_noinline sonicsv_hot size_t csv_neon_qscan_batch(
    const char *pos, size_t nblocks, char delim, char quote,
    uint64_t carry_in, unsigned quiet_in, const char *fs_in,
    csv_qblk_t *out, bool *hit_bad) {
    static const uint8_t crlf_tbl[16] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0, 0, 0xFF, 0, 0};
    static const uint8_t weights_tbl[16] = {1, 2, 4, 8, 16, 32, 64, 128,
                                            1, 2, 4, 8, 16, 32, 64, 128};
    const uint8x16_t v_delim = vdupq_n_u8((uint8_t)delim);
    const uint8x16_t v_quote = vdupq_n_u8((uint8_t)quote);
    const uint8x16_t v_crlf  = vld1q_u8(crlf_tbl);
    const uint8x16_t v_w     = vld1q_u8(weights_tbl);
    uint64_t carry = carry_in;
    unsigned quiet = quiet_in;
    const char *fs_approx = fs_in;
    *hit_bad = false;

    for (size_t k = 0; k < nblocks; k++) {
        const char *const base = pos + k * 64;
        if (sonicsv_unlikely(base - fs_approx > CSV_FAST_QLONG)) return k;
        const uint8_t *p = (const uint8_t *)base;
        const uint8x16_t b0 = vld1q_u8(p);
        const uint8x16_t b1 = vld1q_u8(p + 16);
        const uint8x16_t b2 = vld1q_u8(p + 32);
        const uint8x16_t b3 = vld1q_u8(p + 48);

        const uint8x16_t q0 = vceqq_u8(b0, v_quote), q1 = vceqq_u8(b1, v_quote);
        const uint8x16_t q2 = vceqq_u8(b2, v_quote), q3 = vceqq_u8(b3, v_quote);
        const uint8x16_t s0 = vorrq_u8(vceqq_u8(b0, v_delim), vqtbl1q_u8(v_crlf, b0));
        const uint8x16_t s1 = vorrq_u8(vceqq_u8(b1, v_delim), vqtbl1q_u8(v_crlf, b1));
        const uint8x16_t s2 = vorrq_u8(vceqq_u8(b2, v_delim), vqtbl1q_u8(v_crlf, b2));
        const uint8x16_t s3 = vorrq_u8(vceqq_u8(b3, v_delim), vqtbl1q_u8(v_crlf, b3));

        const uint8x16_t folded = vpaddq_u8(csv_neon_fold32_w(q0, q1, q2, q3, v_w),
                                            csv_neon_fold32_w(s0, s1, s2, s3, v_w));
        const uint64_t quotes = csv_neon_lane64(folded, 0);
        const uint64_t seps   = csv_neon_lane64(folded, 1);

#if SONICSV_HAVE_PMULL
        CSV_QSCAN_STEP(vgetq_lane_u64(
            vreinterpretq_u64_p128(vmull_p64((poly64_t)quotes, (poly64_t)~0ull)), 0));
#else
        CSV_QSCAN_STEP(csv_prefix_xor64_sw(quotes));
#endif
    }
    return nblocks;
}

CSV_DEFINE_QBLOCKS_DRIVER(csv_fast_qblocks_neon_driver, )

static csv_error_t csv_fast_qblocks_neon(
    csv_parser_t *p, csv_fast_ctx_t *c, const char *chunk, const char **walk_to) {
    return csv_fast_qblocks_neon_driver(p, c, chunk, walk_to, csv_neon_qscan_batch);
}

CSV_DEFINE_DRAIN_LF(neon, )

static sonicsv_noinline sonicsv_hot csv_error_t csv_fast_loop_neon(csv_parser_t *p, csv_fast_ctx_t *c) {
    const char *const end = c->end;
    const char *pos = c->field_start;
    const char delim = c->delim;
    const char quote = c->quote;
    csv_fast_blk_t b;
    csv_fast_blk_begin(p, c, &b);

    uint64_t masks[CSV_SIMD_BATCH * 2];
    uint8_t cnts[CSV_SIMD_BATCH];
    size_t batch_cap = CSV_SIMD_BATCH;
    bool seen_cr = false;

    while (pos + 64 <= end) {
        size_t nblocks = (size_t)(end - pos) >> 6;
        if (nblocks > batch_cap) nblocks = batch_cap;

        uint64_t nonempty = 0;
        const bool hit_quote = csv_neon_scan_batch(pos, nblocks, delim, quote, masks, cnts, &nonempty);
        const size_t limit_blk = sonicsv_unlikely(hit_quote)
            ? csv_neon_find_first_quote_block(pos, nblocks, quote)
            : nblocks;

        size_t k = 0;
#if SONICSV_LITTLE_ENDIAN
        if (sonicsv_likely(!seen_cr && b.cr_carry == 0 && b.limit > 0 && limit_blk > 0)) {
            if (nonempty == ~0ull && limit_blk == CSV_SIMD_BATCH) {
                csv_error_t err = csv_neon_drain_lf_dense(
                    p, c, &b, pos, limit_blk, masks, cnts, &seen_cr, &k);
                if (sonicsv_unlikely(err != CSV_OK)) return err;
            } else if (nonempty) {
                csv_error_t err = csv_neon_drain_lf_sparse(
                    p, c, &b, pos, limit_blk, nonempty, masks, cnts, &seen_cr, &k);
                if (sonicsv_unlikely(err != CSV_OK)) return err;
            } else {
                k = limit_blk;
            }
        }
#endif
        for (; k < limit_blk; k++) {
            uint64_t dm = masks[2 * k];
            uint64_t nl = masks[2 * k + 1];
#if SONICSV_BIG_ENDIAN
            dm = csv_bswap64(dm);
            nl = csv_bswap64(nl);
#endif
            const uint64_t sep = dm | nl;
            if ((sep | b.cr_carry) == 0) continue;

            const char *const base = pos + k * 64;
            const uint64_t cr = nl ? csv_extract_cr(base, nl) : 0ull;
            csv_error_t err = csv_fast_block(p, c, &b, base, sep, nl, cr);
            if (sonicsv_unlikely(err != CSV_OK)) return err;
        }

        pos += limit_blk * 64;
        if (sonicsv_unlikely(hit_quote)) {
            batch_cap = 4;
            csv_fast_blk_end(p, c, &b);
            csv_error_t err = csv_fast_quoted_run(p, c, csv_fast_qblocks_neon, pos);
            if (sonicsv_unlikely(err != CSV_OK)) return err;
            pos = c->field_start;
            csv_fast_blk_begin(p, c, &b);
        } else if (batch_cap < CSV_SIMD_BATCH) {
            batch_cap <<= 1;
        }
    }

    csv_fast_blk_end(p, c, &b);
    return CSV_OK;
}
#endif

#ifdef HAVE_SSE4_2
// ---------------------------------------------------------------------------
// x86_64 2-stage SIMD engines: SSE4.2, AVX (1.0 VEX), AVX2, AVX-512 (F+BW),
// each with optional runtime-dispatched PCLMULQDQ quoted prefix-XOR.
//
// Stage-2 drainers are compiled with ONLY scalar bit-manipulation targets
// (popcnt for SSE4.2/AVX; popcnt+bmi for AVX2/AVX-512) — zero YMM/ZMM state is
// touched in Stage 2, eliminating vector spills and per-row vzeroupper across
// row_callback invocations.
// ---------------------------------------------------------------------------
CSV_DEFINE_DRAIN_LF(x86_popcnt, SONICSV_TARGET("sse4.2,popcnt"))
CSV_DEFINE_QBLOCKS_DRIVER(csv_fast_qblocks_x86_popcnt_driver, SONICSV_TARGET("sse4.2,popcnt"))

#if defined(HAVE_AVX2) || defined(HAVE_AVX512)
CSV_DEFINE_DRAIN_LF(x86_bmi, SONICSV_TARGET("popcnt,bmi"))
CSV_DEFINE_QBLOCKS_DRIVER(csv_fast_qblocks_x86_bmi_driver, SONICSV_TARGET("popcnt,bmi"))
#endif

#define CSV_SSE_MASK64(q0, q1, q2, q3) \
    ((uint64_t)(uint32_t)_mm_movemask_epi8(q0) | \
     ((uint64_t)(uint32_t)_mm_movemask_epi8(q1) << 16) | \
     ((uint64_t)(uint32_t)_mm_movemask_epi8(q2) << 32) | \
     ((uint64_t)(uint32_t)_mm_movemask_epi8(q3) << 48))

#ifdef HAVE_PCLMUL
#define CSV_PCLMUL_PX(quotes, v_all1) \
    ((uint64_t)_mm_cvtsi128_si64( \
        _mm_clmulepi64_si128(_mm_cvtsi64_si128((long long)(quotes)), (v_all1), 0x00)))
#endif

// Shared x86_64 outer batch driver (drives SSE4.2, AVX, AVX2, AVX-512).
static sonicsv_noinline sonicsv_hot csv_error_t csv_fast_loop_x86_batched(
    csv_parser_t *p, csv_fast_ctx_t *c,
    csv_scan_batch_fn scan_fn, csv_find_qblk_fn find_qblk_fn,
    csv_fast_qblocks_fn qblocks_fn, bool use_bmi) {
#if !defined(HAVE_AVX2) && !defined(HAVE_AVX512)
    (void)use_bmi;
#endif
    const char *const end = c->end;
    const char *pos = c->field_start;
    const char delim = c->delim;
    const char quote = c->quote;
    csv_fast_blk_t b;
    csv_fast_blk_begin(p, c, &b);

    uint64_t masks[CSV_SIMD_BATCH * 2];
    uint8_t cnts[CSV_SIMD_BATCH];
    size_t batch_cap = CSV_SIMD_BATCH;
    bool seen_cr = false;

    while (pos + 64 <= end) {
        size_t nblocks = (size_t)(end - pos) >> 6;
        if (nblocks > batch_cap) nblocks = batch_cap;

        uint64_t nonempty = 0;
        const bool hit_quote = scan_fn(pos, nblocks, delim, quote, masks, cnts, &nonempty);
        const size_t limit_blk = sonicsv_unlikely(hit_quote)
            ? find_qblk_fn(pos, nblocks, quote)
            : nblocks;

        size_t k = 0;
        if (sonicsv_likely(!seen_cr && b.cr_carry == 0 && b.limit > 0 && limit_blk > 0)) {
            if (nonempty == ~0ull && limit_blk == CSV_SIMD_BATCH) {
                csv_error_t err =
#if defined(HAVE_AVX2) || defined(HAVE_AVX512)
                    use_bmi
                    ? csv_x86_bmi_drain_lf_dense(p, c, &b, pos, limit_blk, masks, cnts, &seen_cr, &k)
                    :
#endif
                      csv_x86_popcnt_drain_lf_dense(p, c, &b, pos, limit_blk, masks, cnts, &seen_cr, &k);
                if (sonicsv_unlikely(err != CSV_OK)) return err;
            } else if (nonempty) {
                csv_error_t err =
#if defined(HAVE_AVX2) || defined(HAVE_AVX512)
                    use_bmi
                    ? csv_x86_bmi_drain_lf_sparse(p, c, &b, pos, limit_blk, nonempty, masks, cnts, &seen_cr, &k)
                    :
#endif
                      csv_x86_popcnt_drain_lf_sparse(p, c, &b, pos, limit_blk, nonempty, masks, cnts, &seen_cr, &k);
                if (sonicsv_unlikely(err != CSV_OK)) return err;
            } else {
                k = limit_blk;
            }
        }
        for (; k < limit_blk; k++) {
            const uint64_t dm = masks[2 * k];
            const uint64_t nl = masks[2 * k + 1];
            const uint64_t sep = dm | nl;
            if ((sep | b.cr_carry) == 0) continue;

            const char *const base = pos + k * 64;
            const uint64_t cr = nl ? csv_extract_cr(base, nl) : 0ull;
            csv_error_t err = csv_fast_block(p, c, &b, base, sep, nl, cr);
            if (sonicsv_unlikely(err != CSV_OK)) return err;
        }

        pos += limit_blk * 64;
        if (sonicsv_unlikely(hit_quote)) {
            batch_cap = 4;
            csv_fast_blk_end(p, c, &b);
            csv_error_t err = csv_fast_quoted_run(p, c, qblocks_fn, pos);
            if (sonicsv_unlikely(err != CSV_OK)) return err;
            pos = c->field_start;
            csv_fast_blk_begin(p, c, &b);
        } else if (batch_cap < CSV_SIMD_BATCH) {
            batch_cap <<= 1;
        }
    }

    csv_fast_blk_end(p, c, &b);
    return CSV_OK;
}

// --- SSE4.2 + POPCNT (optional PCLMULQDQ) ---
SONICSV_TARGET("sse4.2,popcnt")
static sonicsv_noinline sonicsv_hot bool csv_sse42_scan_batch(
    const char *pos, size_t nblocks, char delim, char quote,
    uint64_t *out_masks, uint8_t *out_cnts, uint64_t *out_nonempty) {
    const __m128i v_delim = _mm_set1_epi8(delim);
    const __m128i v_nl    = _mm_set1_epi8('\n');
    const __m128i v_cr    = _mm_set1_epi8('\r');
    const __m128i v_quote = _mm_set1_epi8(quote);
    __m128i any_q = _mm_setzero_si128();
    uint64_t nonempty = 0;

    for (size_t k = 0; k < nblocks; k++) {
        const char *const p = pos + k * 64;
        const __m128i c0 = _mm_loadu_si128((const __m128i *)p);
        const __m128i c1 = _mm_loadu_si128((const __m128i *)(p + 16));
        const __m128i c2 = _mm_loadu_si128((const __m128i *)(p + 32));
        const __m128i c3 = _mm_loadu_si128((const __m128i *)(p + 48));

        any_q = _mm_or_si128(any_q, _mm_or_si128(
            _mm_or_si128(_mm_cmpeq_epi8(c0, v_quote), _mm_cmpeq_epi8(c1, v_quote)),
            _mm_or_si128(_mm_cmpeq_epi8(c2, v_quote), _mm_cmpeq_epi8(c3, v_quote))));

        const uint64_t dm = CSV_SSE_MASK64(
            _mm_cmpeq_epi8(c0, v_delim), _mm_cmpeq_epi8(c1, v_delim),
            _mm_cmpeq_epi8(c2, v_delim), _mm_cmpeq_epi8(c3, v_delim));
        const uint64_t nl = CSV_SSE_MASK64(
            _mm_or_si128(_mm_cmpeq_epi8(c0, v_nl), _mm_cmpeq_epi8(c0, v_cr)),
            _mm_or_si128(_mm_cmpeq_epi8(c1, v_nl), _mm_cmpeq_epi8(c1, v_cr)),
            _mm_or_si128(_mm_cmpeq_epi8(c2, v_nl), _mm_cmpeq_epi8(c2, v_cr)),
            _mm_or_si128(_mm_cmpeq_epi8(c3, v_nl), _mm_cmpeq_epi8(c3, v_cr)));

        out_masks[2 * k]     = dm;
        out_masks[2 * k + 1] = nl;
        const uint64_t sep = dm | nl;
        out_cnts[k] = (uint8_t)csv_popcount64(sep);
        nonempty |= (uint64_t)(sep != 0) << k;
    }
    *out_nonempty = nonempty;
    return _mm_movemask_epi8(any_q) != 0;
}

SONICSV_TARGET("sse4.2")
static sonicsv_noinline size_t csv_sse42_find_first_quote_block(
    const char *pos, size_t nblocks, char quote) {
    const __m128i v_quote = _mm_set1_epi8(quote);
    for (size_t k = 0; k < nblocks; k++) {
        const char *const p = pos + k * 64;
        const __m128i any = _mm_or_si128(
            _mm_or_si128(_mm_cmpeq_epi8(_mm_loadu_si128((const __m128i *)p), v_quote),
                         _mm_cmpeq_epi8(_mm_loadu_si128((const __m128i *)(p + 16)), v_quote)),
            _mm_or_si128(_mm_cmpeq_epi8(_mm_loadu_si128((const __m128i *)(p + 32)), v_quote),
                         _mm_cmpeq_epi8(_mm_loadu_si128((const __m128i *)(p + 48)), v_quote)));
        if (_mm_movemask_epi8(any)) return k;
    }
    return nblocks;
}

#define CSV_SSE_LOAD_QMASKS(base, quotes_var, seps_var) \
    const __m128i b0 = _mm_loadu_si128((const __m128i *)(base)); \
    const __m128i b1 = _mm_loadu_si128((const __m128i *)((base) + 16)); \
    const __m128i b2 = _mm_loadu_si128((const __m128i *)((base) + 32)); \
    const __m128i b3 = _mm_loadu_si128((const __m128i *)((base) + 48)); \
    const uint64_t quotes_var = CSV_SSE_MASK64( \
        _mm_cmpeq_epi8(b0, v_quote), _mm_cmpeq_epi8(b1, v_quote), \
        _mm_cmpeq_epi8(b2, v_quote), _mm_cmpeq_epi8(b3, v_quote)); \
    const uint64_t seps_var = CSV_SSE_MASK64( \
        _mm_or_si128(_mm_or_si128(_mm_cmpeq_epi8(b0, v_delim), _mm_cmpeq_epi8(b0, v_nl)), _mm_cmpeq_epi8(b0, v_cr)), \
        _mm_or_si128(_mm_or_si128(_mm_cmpeq_epi8(b1, v_delim), _mm_cmpeq_epi8(b1, v_nl)), _mm_cmpeq_epi8(b1, v_cr)), \
        _mm_or_si128(_mm_or_si128(_mm_cmpeq_epi8(b2, v_delim), _mm_cmpeq_epi8(b2, v_nl)), _mm_cmpeq_epi8(b2, v_cr)), \
        _mm_or_si128(_mm_or_si128(_mm_cmpeq_epi8(b3, v_delim), _mm_cmpeq_epi8(b3, v_nl)), _mm_cmpeq_epi8(b3, v_cr)))

SONICSV_TARGET("sse4.2,popcnt")
static sonicsv_noinline sonicsv_hot size_t csv_sse42_qscan_batch(
    const char *pos, size_t nblocks, char delim, char quote,
    uint64_t carry_in, unsigned quiet_in, const char *fs_in,
    csv_qblk_t *out, bool *hit_bad) {
    const __m128i v_delim = _mm_set1_epi8(delim);
    const __m128i v_nl    = _mm_set1_epi8('\n');
    const __m128i v_cr    = _mm_set1_epi8('\r');
    const __m128i v_quote = _mm_set1_epi8(quote);
    uint64_t carry = carry_in;
    unsigned quiet = quiet_in;
    const char *fs_approx = fs_in;
    *hit_bad = false;
    for (size_t k = 0; k < nblocks; k++) {
        const char *const base = pos + k * 64;
        if (sonicsv_unlikely(base - fs_approx > CSV_FAST_QLONG)) return k;
        CSV_SSE_LOAD_QMASKS(base, quotes, seps);
        CSV_QSCAN_STEP(csv_prefix_xor64_sw(quotes));
    }
    return nblocks;
}

static csv_error_t csv_fast_qblocks_sse42(
    csv_parser_t *p, csv_fast_ctx_t *c, const char *chunk, const char **walk_to) {
    return csv_fast_qblocks_x86_popcnt_driver(p, c, chunk, walk_to, csv_sse42_qscan_batch);
}

#ifdef HAVE_PCLMUL
SONICSV_TARGET("sse4.2,popcnt,pclmul")
static sonicsv_noinline sonicsv_hot size_t csv_sse42_pclmul_qscan_batch(
    const char *pos, size_t nblocks, char delim, char quote,
    uint64_t carry_in, unsigned quiet_in, const char *fs_in,
    csv_qblk_t *out, bool *hit_bad) {
    const __m128i v_delim = _mm_set1_epi8(delim);
    const __m128i v_nl    = _mm_set1_epi8('\n');
    const __m128i v_cr    = _mm_set1_epi8('\r');
    const __m128i v_quote = _mm_set1_epi8(quote);
    const __m128i v_all1  = _mm_set1_epi8(-1);
    uint64_t carry = carry_in;
    unsigned quiet = quiet_in;
    const char *fs_approx = fs_in;
    *hit_bad = false;
    for (size_t k = 0; k < nblocks; k++) {
        const char *const base = pos + k * 64;
        if (sonicsv_unlikely(base - fs_approx > CSV_FAST_QLONG)) return k;
        CSV_SSE_LOAD_QMASKS(base, quotes, seps);
        CSV_QSCAN_STEP(CSV_PCLMUL_PX(quotes, v_all1));
    }
    return nblocks;
}

static csv_error_t csv_fast_qblocks_sse42_pclmul(
    csv_parser_t *p, csv_fast_ctx_t *c, const char *chunk, const char **walk_to) {
    return csv_fast_qblocks_x86_popcnt_driver(p, c, chunk, walk_to, csv_sse42_pclmul_qscan_batch);
}
#endif

static csv_error_t csv_fast_loop_sse42(csv_parser_t *p, csv_fast_ctx_t *c) {
#ifdef HAVE_PCLMUL
    const csv_fast_qblocks_fn qb = (p->simd_features & CSV_SIMD_PCLMUL)
        ? csv_fast_qblocks_sse42_pclmul
        : csv_fast_qblocks_sse42;
#else
    const csv_fast_qblocks_fn qb = csv_fast_qblocks_sse42;
#endif
    return csv_fast_loop_x86_batched(p, c, csv_sse42_scan_batch,
                                     csv_sse42_find_first_quote_block, qb, false);
}

// --- AVX 1.0 (VEX 3-operand 128-bit) + POPCNT (optional PCLMULQDQ) ---
#ifdef HAVE_AVX
SONICSV_TARGET("avx,popcnt")
static sonicsv_noinline sonicsv_hot bool csv_avx_scan_batch(
    const char *pos, size_t nblocks, char delim, char quote,
    uint64_t *out_masks, uint8_t *out_cnts, uint64_t *out_nonempty) {
    const __m128i v_delim = _mm_set1_epi8(delim);
    const __m128i v_nl    = _mm_set1_epi8('\n');
    const __m128i v_cr    = _mm_set1_epi8('\r');
    const __m128i v_quote = _mm_set1_epi8(quote);
    __m128i any_q = _mm_setzero_si128();
    uint64_t nonempty = 0;

    for (size_t k = 0; k < nblocks; k++) {
        const char *const p = pos + k * 64;
        const __m128i c0 = _mm_loadu_si128((const __m128i *)p);
        const __m128i c1 = _mm_loadu_si128((const __m128i *)(p + 16));
        const __m128i c2 = _mm_loadu_si128((const __m128i *)(p + 32));
        const __m128i c3 = _mm_loadu_si128((const __m128i *)(p + 48));

        any_q = _mm_or_si128(any_q, _mm_or_si128(
            _mm_or_si128(_mm_cmpeq_epi8(c0, v_quote), _mm_cmpeq_epi8(c1, v_quote)),
            _mm_or_si128(_mm_cmpeq_epi8(c2, v_quote), _mm_cmpeq_epi8(c3, v_quote))));

        const uint64_t dm = CSV_SSE_MASK64(
            _mm_cmpeq_epi8(c0, v_delim), _mm_cmpeq_epi8(c1, v_delim),
            _mm_cmpeq_epi8(c2, v_delim), _mm_cmpeq_epi8(c3, v_delim));
        const uint64_t nl = CSV_SSE_MASK64(
            _mm_or_si128(_mm_cmpeq_epi8(c0, v_nl), _mm_cmpeq_epi8(c0, v_cr)),
            _mm_or_si128(_mm_cmpeq_epi8(c1, v_nl), _mm_cmpeq_epi8(c1, v_cr)),
            _mm_or_si128(_mm_cmpeq_epi8(c2, v_nl), _mm_cmpeq_epi8(c2, v_cr)),
            _mm_or_si128(_mm_cmpeq_epi8(c3, v_nl), _mm_cmpeq_epi8(c3, v_cr)));

        out_masks[2 * k]     = dm;
        out_masks[2 * k + 1] = nl;
        const uint64_t sep = dm | nl;
        out_cnts[k] = (uint8_t)csv_popcount64(sep);
        nonempty |= (uint64_t)(sep != 0) << k;
    }
    *out_nonempty = nonempty;
    return _mm_movemask_epi8(any_q) != 0;
}

SONICSV_TARGET("avx")
static sonicsv_noinline size_t csv_avx_find_first_quote_block(
    const char *pos, size_t nblocks, char quote) {
    const __m128i v_quote = _mm_set1_epi8(quote);
    for (size_t k = 0; k < nblocks; k++) {
        const char *const p = pos + k * 64;
        const __m128i any = _mm_or_si128(
            _mm_or_si128(_mm_cmpeq_epi8(_mm_loadu_si128((const __m128i *)p), v_quote),
                         _mm_cmpeq_epi8(_mm_loadu_si128((const __m128i *)(p + 16)), v_quote)),
            _mm_or_si128(_mm_cmpeq_epi8(_mm_loadu_si128((const __m128i *)(p + 32)), v_quote),
                         _mm_cmpeq_epi8(_mm_loadu_si128((const __m128i *)(p + 48)), v_quote)));
        if (_mm_movemask_epi8(any)) return k;
    }
    return nblocks;
}

SONICSV_TARGET("avx,popcnt")
static sonicsv_noinline sonicsv_hot size_t csv_avx_qscan_batch(
    const char *pos, size_t nblocks, char delim, char quote,
    uint64_t carry_in, unsigned quiet_in, const char *fs_in,
    csv_qblk_t *out, bool *hit_bad) {
    const __m128i v_delim = _mm_set1_epi8(delim);
    const __m128i v_nl    = _mm_set1_epi8('\n');
    const __m128i v_cr    = _mm_set1_epi8('\r');
    const __m128i v_quote = _mm_set1_epi8(quote);
    uint64_t carry = carry_in;
    unsigned quiet = quiet_in;
    const char *fs_approx = fs_in;
    *hit_bad = false;
    for (size_t k = 0; k < nblocks; k++) {
        const char *const base = pos + k * 64;
        if (sonicsv_unlikely(base - fs_approx > CSV_FAST_QLONG)) return k;
        CSV_SSE_LOAD_QMASKS(base, quotes, seps);
        CSV_QSCAN_STEP(csv_prefix_xor64_sw(quotes));
    }
    return nblocks;
}

static csv_error_t csv_fast_qblocks_avx(
    csv_parser_t *p, csv_fast_ctx_t *c, const char *chunk, const char **walk_to) {
    return csv_fast_qblocks_x86_popcnt_driver(p, c, chunk, walk_to, csv_avx_qscan_batch);
}

#ifdef HAVE_PCLMUL
SONICSV_TARGET("avx,popcnt,pclmul")
static sonicsv_noinline sonicsv_hot size_t csv_avx_pclmul_qscan_batch(
    const char *pos, size_t nblocks, char delim, char quote,
    uint64_t carry_in, unsigned quiet_in, const char *fs_in,
    csv_qblk_t *out, bool *hit_bad) {
    const __m128i v_delim = _mm_set1_epi8(delim);
    const __m128i v_nl    = _mm_set1_epi8('\n');
    const __m128i v_cr    = _mm_set1_epi8('\r');
    const __m128i v_quote = _mm_set1_epi8(quote);
    const __m128i v_all1  = _mm_set1_epi8(-1);
    uint64_t carry = carry_in;
    unsigned quiet = quiet_in;
    const char *fs_approx = fs_in;
    *hit_bad = false;
    for (size_t k = 0; k < nblocks; k++) {
        const char *const base = pos + k * 64;
        if (sonicsv_unlikely(base - fs_approx > CSV_FAST_QLONG)) return k;
        CSV_SSE_LOAD_QMASKS(base, quotes, seps);
        CSV_QSCAN_STEP(CSV_PCLMUL_PX(quotes, v_all1));
    }
    return nblocks;
}

static csv_error_t csv_fast_qblocks_avx_pclmul(
    csv_parser_t *p, csv_fast_ctx_t *c, const char *chunk, const char **walk_to) {
    return csv_fast_qblocks_x86_popcnt_driver(p, c, chunk, walk_to, csv_avx_pclmul_qscan_batch);
}
#endif

static csv_error_t csv_fast_loop_avx(csv_parser_t *p, csv_fast_ctx_t *c) {
#ifdef HAVE_PCLMUL
    const csv_fast_qblocks_fn qb = (p->simd_features & CSV_SIMD_PCLMUL)
        ? csv_fast_qblocks_avx_pclmul
        : csv_fast_qblocks_avx;
#else
    const csv_fast_qblocks_fn qb = csv_fast_qblocks_avx;
#endif
    return csv_fast_loop_x86_batched(p, c, csv_avx_scan_batch,
                                     csv_avx_find_first_quote_block, qb, false);
}
#endif  // HAVE_AVX

#undef CSV_SSE_LOAD_QMASKS
#undef CSV_SSE_MASK64

// --- AVX2 + POPCNT + BMI1 (optional PCLMULQDQ) ---
#ifdef HAVE_AVX2
#define CSV_AVX2_MASK64(lo, hi) \
    ((uint64_t)(uint32_t)_mm256_movemask_epi8(lo) | \
     ((uint64_t)(uint32_t)_mm256_movemask_epi8(hi) << 32))

#define CSV_AVX2_LOAD_QMASKS(base, quotes_var, seps_var) \
    const __m256i lo = _mm256_loadu_si256((const __m256i *)(base)); \
    const __m256i hi = _mm256_loadu_si256((const __m256i *)((base) + 32)); \
    const uint64_t quotes_var = CSV_AVX2_MASK64( \
        _mm256_cmpeq_epi8(lo, v_quote), _mm256_cmpeq_epi8(hi, v_quote)); \
    const uint64_t seps_var = CSV_AVX2_MASK64( \
        _mm256_or_si256(_mm256_or_si256(_mm256_cmpeq_epi8(lo, v_delim), _mm256_cmpeq_epi8(lo, v_nl)), \
                        _mm256_cmpeq_epi8(lo, v_cr)), \
        _mm256_or_si256(_mm256_or_si256(_mm256_cmpeq_epi8(hi, v_delim), _mm256_cmpeq_epi8(hi, v_nl)), \
                        _mm256_cmpeq_epi8(hi, v_cr)))

SONICSV_TARGET("avx2,popcnt,bmi")
static sonicsv_noinline sonicsv_hot bool csv_avx2_scan_batch(
    const char *pos, size_t nblocks, char delim, char quote,
    uint64_t *out_masks, uint8_t *out_cnts, uint64_t *out_nonempty) {
    const __m256i v_delim = _mm256_set1_epi8(delim);
    const __m256i v_nl    = _mm256_set1_epi8('\n');
    const __m256i v_cr    = _mm256_set1_epi8('\r');
    const __m256i v_quote = _mm256_set1_epi8(quote);
    __m256i any_q0 = _mm256_setzero_si256();
    __m256i any_q1 = _mm256_setzero_si256();
    uint64_t nonempty = 0;
    size_t k = 0;

    // 128 bytes (2x 64-byte blocks) per iteration for 2-wide AVX2 execution ports.
    for (; k + 1 < nblocks; k += 2) {
        const char *const p = pos + k * 64;
        const __m256i a0 = _mm256_loadu_si256((const __m256i *)p);
        const __m256i a1 = _mm256_loadu_si256((const __m256i *)(p + 32));
        any_q0 = _mm256_or_si256(any_q0, _mm256_or_si256(_mm256_cmpeq_epi8(a0, v_quote),
                                                         _mm256_cmpeq_epi8(a1, v_quote)));
        const uint64_t dm0 = CSV_AVX2_MASK64(_mm256_cmpeq_epi8(a0, v_delim),
                                             _mm256_cmpeq_epi8(a1, v_delim));
        const uint64_t nl0 = CSV_AVX2_MASK64(
            _mm256_or_si256(_mm256_cmpeq_epi8(a0, v_nl), _mm256_cmpeq_epi8(a0, v_cr)),
            _mm256_or_si256(_mm256_cmpeq_epi8(a1, v_nl), _mm256_cmpeq_epi8(a1, v_cr)));
        out_masks[2 * k]     = dm0;
        out_masks[2 * k + 1] = nl0;
        const uint64_t sep0 = dm0 | nl0;
        out_cnts[k] = (uint8_t)csv_popcount64(sep0);

        const __m256i b0 = _mm256_loadu_si256((const __m256i *)(p + 64));
        const __m256i b1 = _mm256_loadu_si256((const __m256i *)(p + 96));
        any_q1 = _mm256_or_si256(any_q1, _mm256_or_si256(_mm256_cmpeq_epi8(b0, v_quote),
                                                         _mm256_cmpeq_epi8(b1, v_quote)));
        const uint64_t dm1 = CSV_AVX2_MASK64(_mm256_cmpeq_epi8(b0, v_delim),
                                             _mm256_cmpeq_epi8(b1, v_delim));
        const uint64_t nl1 = CSV_AVX2_MASK64(
            _mm256_or_si256(_mm256_cmpeq_epi8(b0, v_nl), _mm256_cmpeq_epi8(b0, v_cr)),
            _mm256_or_si256(_mm256_cmpeq_epi8(b1, v_nl), _mm256_cmpeq_epi8(b1, v_cr)));
        out_masks[2 * k + 2] = dm1;
        out_masks[2 * k + 3] = nl1;
        const uint64_t sep1 = dm1 | nl1;
        out_cnts[k + 1] = (uint8_t)csv_popcount64(sep1);

        nonempty |= ((uint64_t)(sep0 != 0) | ((uint64_t)(sep1 != 0) << 1)) << k;
    }
    if (k < nblocks) {
        const char *const p = pos + k * 64;
        const __m256i a0 = _mm256_loadu_si256((const __m256i *)p);
        const __m256i a1 = _mm256_loadu_si256((const __m256i *)(p + 32));
        any_q0 = _mm256_or_si256(any_q0, _mm256_or_si256(_mm256_cmpeq_epi8(a0, v_quote),
                                                         _mm256_cmpeq_epi8(a1, v_quote)));
        const uint64_t dm0 = CSV_AVX2_MASK64(_mm256_cmpeq_epi8(a0, v_delim),
                                             _mm256_cmpeq_epi8(a1, v_delim));
        const uint64_t nl0 = CSV_AVX2_MASK64(
            _mm256_or_si256(_mm256_cmpeq_epi8(a0, v_nl), _mm256_cmpeq_epi8(a0, v_cr)),
            _mm256_or_si256(_mm256_cmpeq_epi8(a1, v_nl), _mm256_cmpeq_epi8(a1, v_cr)));
        out_masks[2 * k]     = dm0;
        out_masks[2 * k + 1] = nl0;
        const uint64_t sep0 = dm0 | nl0;
        out_cnts[k] = (uint8_t)csv_popcount64(sep0);
        nonempty |= (uint64_t)(sep0 != 0) << k;
    }
    *out_nonempty = nonempty;
    return _mm256_movemask_epi8(_mm256_or_si256(any_q0, any_q1)) != 0;
}

SONICSV_TARGET("avx2")
static sonicsv_noinline size_t csv_avx2_find_first_quote_block(
    const char *pos, size_t nblocks, char quote) {
    const __m256i v_quote = _mm256_set1_epi8(quote);
    for (size_t k = 0; k < nblocks; k++) {
        const char *const p = pos + k * 64;
        const __m256i any = _mm256_or_si256(
            _mm256_cmpeq_epi8(_mm256_loadu_si256((const __m256i *)p), v_quote),
            _mm256_cmpeq_epi8(_mm256_loadu_si256((const __m256i *)(p + 32)), v_quote));
        if (_mm256_movemask_epi8(any)) return k;
    }
    return nblocks;
}

SONICSV_TARGET("avx2,popcnt,bmi")
static sonicsv_noinline sonicsv_hot size_t csv_avx2_qscan_batch(
    const char *pos, size_t nblocks, char delim, char quote,
    uint64_t carry_in, unsigned quiet_in, const char *fs_in,
    csv_qblk_t *out, bool *hit_bad) {
    const __m256i v_delim = _mm256_set1_epi8(delim);
    const __m256i v_nl    = _mm256_set1_epi8('\n');
    const __m256i v_cr    = _mm256_set1_epi8('\r');
    const __m256i v_quote = _mm256_set1_epi8(quote);
    uint64_t carry = carry_in;
    unsigned quiet = quiet_in;
    const char *fs_approx = fs_in;
    *hit_bad = false;
    for (size_t k = 0; k < nblocks; k++) {
        const char *const base = pos + k * 64;
        if (sonicsv_unlikely(base - fs_approx > CSV_FAST_QLONG)) return k;
        CSV_AVX2_LOAD_QMASKS(base, quotes, seps);
        CSV_QSCAN_STEP(csv_prefix_xor64_sw(quotes));
    }
    return nblocks;
}

static csv_error_t csv_fast_qblocks_avx2(
    csv_parser_t *p, csv_fast_ctx_t *c, const char *chunk, const char **walk_to) {
    return csv_fast_qblocks_x86_bmi_driver(p, c, chunk, walk_to, csv_avx2_qscan_batch);
}

#ifdef HAVE_PCLMUL
SONICSV_TARGET("avx2,popcnt,bmi,pclmul")
static sonicsv_noinline sonicsv_hot size_t csv_avx2_pclmul_qscan_batch(
    const char *pos, size_t nblocks, char delim, char quote,
    uint64_t carry_in, unsigned quiet_in, const char *fs_in,
    csv_qblk_t *out, bool *hit_bad) {
    const __m256i v_delim = _mm256_set1_epi8(delim);
    const __m256i v_nl    = _mm256_set1_epi8('\n');
    const __m256i v_cr    = _mm256_set1_epi8('\r');
    const __m256i v_quote = _mm256_set1_epi8(quote);
    const __m128i v_all1  = _mm_set1_epi8(-1);
    uint64_t carry = carry_in;
    unsigned quiet = quiet_in;
    const char *fs_approx = fs_in;
    *hit_bad = false;
    for (size_t k = 0; k < nblocks; k++) {
        const char *const base = pos + k * 64;
        if (sonicsv_unlikely(base - fs_approx > CSV_FAST_QLONG)) return k;
        CSV_AVX2_LOAD_QMASKS(base, quotes, seps);
        CSV_QSCAN_STEP(CSV_PCLMUL_PX(quotes, v_all1));
    }
    return nblocks;
}

static csv_error_t csv_fast_qblocks_avx2_pclmul(
    csv_parser_t *p, csv_fast_ctx_t *c, const char *chunk, const char **walk_to) {
    return csv_fast_qblocks_x86_bmi_driver(p, c, chunk, walk_to, csv_avx2_pclmul_qscan_batch);
}
#endif

static csv_error_t csv_fast_loop_avx2(csv_parser_t *p, csv_fast_ctx_t *c) {
#ifdef HAVE_PCLMUL
    const csv_fast_qblocks_fn qb = (p->simd_features & CSV_SIMD_PCLMUL)
        ? csv_fast_qblocks_avx2_pclmul
        : csv_fast_qblocks_avx2;
#else
    const csv_fast_qblocks_fn qb = csv_fast_qblocks_avx2;
#endif
    return csv_fast_loop_x86_batched(p, c, csv_avx2_scan_batch,
                                     csv_avx2_find_first_quote_block, qb, true);
}

#undef CSV_AVX2_LOAD_QMASKS
#undef CSV_AVX2_MASK64
#endif  // HAVE_AVX2

// --- AVX-512 (F+BW) + POPCNT + BMI1 (native 512-bit unquoted & quoted, optional PCLMULQDQ) ---
#ifdef HAVE_AVX512
SONICSV_TARGET("avx512f,avx512bw,popcnt,bmi")
static sonicsv_noinline sonicsv_hot bool csv_avx512_scan_batch(
    const char *pos, size_t nblocks, char delim, char quote,
    uint64_t *out_masks, uint8_t *out_cnts, uint64_t *out_nonempty) {
    const __m512i v_delim = _mm512_set1_epi8(delim);
    const __m512i v_nl    = _mm512_set1_epi8('\n');
    const __m512i v_cr    = _mm512_set1_epi8('\r');
    const __m512i v_quote = _mm512_set1_epi8(quote);
    uint64_t any_q0 = 0, any_q1 = 0;
    uint64_t nonempty = 0;
    size_t k = 0;

    // 128 bytes (2x 64-byte ZMM loads) per iteration.
    for (; k + 1 < nblocks; k += 2) {
        const __m512i b0 = _mm512_loadu_si512((const void *)(pos + k * 64));
        const __m512i b1 = _mm512_loadu_si512((const void *)(pos + k * 64 + 64));

        const uint64_t dm0 = (uint64_t)_mm512_cmpeq_epi8_mask(b0, v_delim);
        const uint64_t nl0 = (uint64_t)_mm512_cmpeq_epi8_mask(b0, v_nl) |
                             (uint64_t)_mm512_cmpeq_epi8_mask(b0, v_cr);
        any_q0 |= (uint64_t)_mm512_cmpeq_epi8_mask(b0, v_quote);
        out_masks[2 * k]     = dm0;
        out_masks[2 * k + 1] = nl0;
        const uint64_t sep0 = dm0 | nl0;
        out_cnts[k] = (uint8_t)csv_popcount64(sep0);

        const uint64_t dm1 = (uint64_t)_mm512_cmpeq_epi8_mask(b1, v_delim);
        const uint64_t nl1 = (uint64_t)_mm512_cmpeq_epi8_mask(b1, v_nl) |
                             (uint64_t)_mm512_cmpeq_epi8_mask(b1, v_cr);
        any_q1 |= (uint64_t)_mm512_cmpeq_epi8_mask(b1, v_quote);
        out_masks[2 * k + 2] = dm1;
        out_masks[2 * k + 3] = nl1;
        const uint64_t sep1 = dm1 | nl1;
        out_cnts[k + 1] = (uint8_t)csv_popcount64(sep1);

        nonempty |= ((uint64_t)(sep0 != 0) | ((uint64_t)(sep1 != 0) << 1)) << k;
    }
    if (k < nblocks) {
        const __m512i b0 = _mm512_loadu_si512((const void *)(pos + k * 64));
        const uint64_t dm0 = (uint64_t)_mm512_cmpeq_epi8_mask(b0, v_delim);
        const uint64_t nl0 = (uint64_t)_mm512_cmpeq_epi8_mask(b0, v_nl) |
                             (uint64_t)_mm512_cmpeq_epi8_mask(b0, v_cr);
        any_q0 |= (uint64_t)_mm512_cmpeq_epi8_mask(b0, v_quote);
        out_masks[2 * k]     = dm0;
        out_masks[2 * k + 1] = nl0;
        const uint64_t sep0 = dm0 | nl0;
        out_cnts[k] = (uint8_t)csv_popcount64(sep0);
        nonempty |= (uint64_t)(sep0 != 0) << k;
    }
    *out_nonempty = nonempty;
    return (any_q0 | any_q1) != 0;
}

SONICSV_TARGET("avx512f,avx512bw")
static sonicsv_noinline size_t csv_avx512_find_first_quote_block(
    const char *pos, size_t nblocks, char quote) {
    const __m512i v_quote = _mm512_set1_epi8(quote);
    for (size_t k = 0; k < nblocks; k++) {
        const __m512i b = _mm512_loadu_si512((const void *)(pos + k * 64));
        if (_mm512_cmpeq_epi8_mask(b, v_quote)) return k;
    }
    return nblocks;
}

SONICSV_TARGET("avx512f,avx512bw,popcnt,bmi")
static sonicsv_noinline sonicsv_hot size_t csv_avx512_qscan_batch(
    const char *pos, size_t nblocks, char delim, char quote,
    uint64_t carry_in, unsigned quiet_in, const char *fs_in,
    csv_qblk_t *out, bool *hit_bad) {
    const __m512i v_delim = _mm512_set1_epi8(delim);
    const __m512i v_nl    = _mm512_set1_epi8('\n');
    const __m512i v_cr    = _mm512_set1_epi8('\r');
    const __m512i v_quote = _mm512_set1_epi8(quote);
    uint64_t carry = carry_in;
    unsigned quiet = quiet_in;
    const char *fs_approx = fs_in;
    *hit_bad = false;
    for (size_t k = 0; k < nblocks; k++) {
        const char *const base = pos + k * 64;
        if (sonicsv_unlikely(base - fs_approx > CSV_FAST_QLONG)) return k;
        const __m512i b = _mm512_loadu_si512((const void *)base);
        const uint64_t quotes = (uint64_t)_mm512_cmpeq_epi8_mask(b, v_quote);
        const uint64_t seps   = (uint64_t)_mm512_cmpeq_epi8_mask(b, v_delim) |
                                (uint64_t)_mm512_cmpeq_epi8_mask(b, v_nl) |
                                (uint64_t)_mm512_cmpeq_epi8_mask(b, v_cr);
        CSV_QSCAN_STEP(csv_prefix_xor64_sw(quotes));
    }
    return nblocks;
}

static csv_error_t csv_fast_qblocks_avx512(
    csv_parser_t *p, csv_fast_ctx_t *c, const char *chunk, const char **walk_to) {
    return csv_fast_qblocks_x86_bmi_driver(p, c, chunk, walk_to, csv_avx512_qscan_batch);
}

#ifdef HAVE_PCLMUL
SONICSV_TARGET("avx512f,avx512bw,popcnt,bmi,pclmul")
static sonicsv_noinline sonicsv_hot size_t csv_avx512_pclmul_qscan_batch(
    const char *pos, size_t nblocks, char delim, char quote,
    uint64_t carry_in, unsigned quiet_in, const char *fs_in,
    csv_qblk_t *out, bool *hit_bad) {
    const __m512i v_delim = _mm512_set1_epi8(delim);
    const __m512i v_nl    = _mm512_set1_epi8('\n');
    const __m512i v_cr    = _mm512_set1_epi8('\r');
    const __m512i v_quote = _mm512_set1_epi8(quote);
    const __m128i v_all1  = _mm_set1_epi8(-1);
    uint64_t carry = carry_in;
    unsigned quiet = quiet_in;
    const char *fs_approx = fs_in;
    *hit_bad = false;
    for (size_t k = 0; k < nblocks; k++) {
        const char *const base = pos + k * 64;
        if (sonicsv_unlikely(base - fs_approx > CSV_FAST_QLONG)) return k;
        const __m512i b = _mm512_loadu_si512((const void *)base);
        const uint64_t quotes = (uint64_t)_mm512_cmpeq_epi8_mask(b, v_quote);
        const uint64_t seps   = (uint64_t)_mm512_cmpeq_epi8_mask(b, v_delim) |
                                (uint64_t)_mm512_cmpeq_epi8_mask(b, v_nl) |
                                (uint64_t)_mm512_cmpeq_epi8_mask(b, v_cr);
        CSV_QSCAN_STEP(CSV_PCLMUL_PX(quotes, v_all1));
    }
    return nblocks;
}

static csv_error_t csv_fast_qblocks_avx512_pclmul(
    csv_parser_t *p, csv_fast_ctx_t *c, const char *chunk, const char **walk_to) {
    return csv_fast_qblocks_x86_bmi_driver(p, c, chunk, walk_to, csv_avx512_pclmul_qscan_batch);
}
#endif

static csv_error_t csv_fast_loop_avx512(csv_parser_t *p, csv_fast_ctx_t *c) {
#ifdef HAVE_PCLMUL
    const csv_fast_qblocks_fn qb = (p->simd_features & CSV_SIMD_PCLMUL)
        ? csv_fast_qblocks_avx512_pclmul
        : csv_fast_qblocks_avx512;
#else
    const csv_fast_qblocks_fn qb = csv_fast_qblocks_avx512;
#endif
    return csv_fast_loop_x86_batched(p, c, csv_avx512_scan_batch,
                                     csv_avx512_find_first_quote_block, qb, true);
}
#endif  // HAVE_AVX512

#ifdef HAVE_PCLMUL
#undef CSV_PCLMUL_PX
#endif
#endif  // HAVE_SSE4_2

#if defined(HAVE_NEON) || defined(HAVE_SSE4_2)
#undef CSV_SIMD_LF_PROCESS_BLOCK
#undef CSV_DEFINE_DRAIN_LF
#undef CSV_QDRIVER_COMMIT
#undef CSV_DEFINE_QBLOCKS_DRIVER
#undef CSV_QSCAN_STEP
#endif

// Run the fast path over [buf, buf+sz), which must start at a row boundary.
// On CSV_OK, *consumed is the length of the prefix that was delivered as whole
// rows (sz when everything was handled); the general loop takes over from
// there. `base_offset` is the absolute input offset of buf.
static sonicsv_noinline sonicsv_hot csv_error_t csv_parse_fast(csv_parser_t *p, const char *buf, size_t sz,
                                              uint64_t base_offset, bool is_final, size_t *consumed) {
    csv_fast_ctx_t c;
    c.buf = buf;
    c.end = buf + sz;
    c.row_start = buf;
    c.field_start = buf;
    c.row_extra = 0;
    c.base_offset = base_offset;
    c.max_field = p->options.max_field_size;
    c.max_row = p->options.max_row_size;
    c.delim = p->options.delimiter;
    c.quote = p->options.quote_char;
    c.double_quote = p->options.double_quote;
    c.is_final = is_final;

    if (p->fields_capacity < 64) {
        if (ensure_capacity((void**)&p->fields, &p->fields_capacity, 64,
                            sizeof(csv_field_t), p) != CSV_OK)
            return CSV_ERROR_OUT_OF_MEMORY;
    }

    csv_error_t err = CSV_OK;
#if defined(HAVE_AVX512)
    if (p->simd_features & CSV_SIMD_AVX512) err = csv_fast_loop_avx512(p, &c);
    else
#endif
#if defined(HAVE_AVX2)
    if (p->simd_features & CSV_SIMD_AVX2) err = csv_fast_loop_avx2(p, &c);
    else
#endif
#if defined(HAVE_AVX)
    if (p->simd_features & CSV_SIMD_AVX) err = csv_fast_loop_avx(p, &c);
    else
#endif
#if defined(HAVE_SSE4_2)
    if (p->simd_features & CSV_SIMD_SSE4_2) err = csv_fast_loop_sse42(p, &c);
    else
#endif
#if defined(HAVE_NEON)
    if (p->simd_features & CSV_SIMD_NEON) err = csv_fast_loop_neon(p, &c);
    else
#endif
    { /* scalar: the walker below handles everything */ }

    // Sub-chunk tail (or the whole buffer without SIMD).
    if (err == CSV_OK) err = csv_fast_walk(p, &c, SIZE_MAX);
    // Input ended right after a delimiter: the row has a trailing empty field.
    if (err == CSV_OK && p->num_fields > 0) {
        if (!is_final) {
            err = CSV_FAST_BAIL;
        } else {
            err = csv_fast_emit_field(p, &c, c.end, 0, false);
            if (err == CSV_OK) err = csv_fast_emit_row(p, &c, c.end);
            c.row_start = c.end;
        }
    }

    if (err == CSV_FAST_BAIL) {
        p->num_fields = 0;
        *consumed = (size_t)(c.row_start - buf);
        return CSV_OK;
    }
    // On an error, rows before the failing one were delivered.
    *consumed = err == CSV_OK ? sz : (size_t)(c.row_start - buf);
    return err;
}

#if SONICSV_PARALLEL_SUPPORTED
static bool csv_parallel_eligible(const csv_parser_t *p);
static csv_error_t csv_parse_parallel(csv_parser_t *p, const char *buf, size_t sz);
#endif

// --- FIXED CSV Parsing Logic ---
SONICSV_API csv_error_t csv_parse_buffer(csv_parser_t *p, const char *buf, size_t sz, bool is_final) {
  // Enhanced parameter validation
  if (!p) return CSV_ERROR_INVALID_ARGS;
  if (sz > 0 && !buf) return CSV_ERROR_INVALID_ARGS;
  if (sz > SIZE_MAX / 2) return CSV_ERROR_INVALID_ARGS; // Prevent overflow
  if (p->options.max_field_size == 0) return CSV_ERROR_INVALID_ARGS;
  if (p->options.max_row_size == 0) return CSV_ERROR_INVALID_ARGS;

#if SONICSV_PARALLEL_SUPPORTED
  // enable_parallel: one large, complete buffer on a parser at a clean row
  // boundary is split across threads (see csv_parse_parallel). Streaming
  // calls (is_final=false) always stay sequential.
  if (sonicsv_unlikely(p->options.enable_parallel) && is_final && !p->in_parallel &&
      sz >= SONICSV_PARALLEL_MIN_BYTES && csv_parallel_eligible(p))
    return csv_parse_parallel(p, buf, sz);
#endif

  // CRLF straddle: a `\r` was consumed as a row terminator at the very end
  // of the previous chunk. If this chunk starts with `\n`, it's the second
  // half of the same CRLF and must be skipped — otherwise the parser would
  // emit a spurious empty row for the lone `\n`.
  if (sonicsv_unlikely(p->pending_lf_skip)) {
    p->pending_lf_skip = false;
    if (sz > 0 && buf[0] == '\n') {
      buf += 1;
      sz -= 1;
      p->current_row_start_offset += 1;
      p->stats.total_bytes_processed += 1;
    }
  }

  // Skip a UTF-8 BOM at the very beginning of the input, even when it is
  // split across calls. The BOM counts as processed input so that row offsets
  // stay absolute byte offsets into the input.
  if (sonicsv_unlikely(!p->bom_done)) {
    size_t have = p->bom_matched;
    size_t take = sz < 3 - have ? sz : 3 - have;
    if (take == 0 || memcmp(buf, CSV_UTF8_BOM + have, take) == 0) {
      buf += take;
      sz -= take;
      have += take;
      if (have == 3) {
        p->bom_done = true;
        p->bom_matched = 0;
        p->stats.total_bytes_processed += 3;
        p->current_row_start_offset = p->stats.total_bytes_processed;
      } else if (!is_final) {
        p->bom_matched = (uint8_t)have;  // undecided: hold the prefix back
        return CSV_OK;
      } else {
        // Input ended with a BOM prefix: those bytes are data.
        p->bom_done = true;
        p->bom_matched = 0;
        return csv_parse_buffer(p, (const char *)CSV_UTF8_BOM, have, true);
      }
    } else {
      // Not a BOM: any held-back prefix bytes are data.
      p->bom_done = true;
      p->bom_matched = 0;
      if (have > 0) {
        csv_error_t e = csv_parse_buffer(p, (const char *)CSV_UTF8_BOM, have, false);
        if (e != CSV_OK) return e;
      }
    }
  }

  // The fast path (csv_parse_fast) is entered from the main loop at every row
  // boundary. It needs the default non-strict, untrimmed semantics and
  // separator/quote characters that can't be confused with each other.
  const bool fast_ok = !p->options.trim_whitespace && !p->options.strict_mode &&
                       p->options.delimiter != p->options.quote_char &&
                       p->options.delimiter != '\n' && p->options.delimiter != '\r' &&
                       p->options.quote_char != '\n' && p->options.quote_char != '\r';

  // Handle unparsed data from previous call.
  //
  // If a row was partially emitted on the previous call, p->fields[] contains
  // entries whose `data` references unparsed_buffer. Growing the buffer here
  // may relocate it; ensure_capacity_relocate_fields fixes those pointers
  // along with the move.
   if (p->unparsed_size > 0) {
     if (sonicsv_unlikely(ensure_capacity_relocate_fields(&p->unparsed_buffer,
                                                          &p->unparsed_capacity,
                                                          p->unparsed_size + sz, p) != CSV_OK))
       return CSV_ERROR_OUT_OF_MEMORY;
     memcpy(p->unparsed_buffer + p->unparsed_size, buf, sz);
     p->unparsed_size += sz;
     buf = p->unparsed_buffer;
     sz = p->unparsed_size;
   }
 
   const char *pos = buf, *end = buf + sz;
   csv_error_t err = CSV_OK;
   const char delimiter = p->options.delimiter, quote_char = p->options.quote_char;
   size_t original_bytes_processed = p->stats.total_bytes_processed;
   // After the fast path stops short of the end, the state machine must parse
   // past that row before the fast path is tried again.
   const char *fast_resume = buf;

   while (pos < end && sonicsv_likely(err == CSV_OK)) {
     char c = *pos;

     switch (p->state) {
       case CSV_STATE_FIELD_START:
         if (fast_ok && p->num_fields == 0 && pos >= fast_resume && p->scan_resume == 0 &&
             (size_t)(end - pos) > CSV_FAST_MIN_BYTES) {
           size_t consumed = 0;
           err = csv_parse_fast(p, pos, (size_t)(end - pos),
                                original_bytes_processed + (uint64_t)(pos - buf), is_final, &consumed);
           pos += consumed;
           p->current_row_start_offset = original_bytes_processed + (pos - buf);
           if (sonicsv_unlikely(err != CSV_OK)) break;
           if (pos == end) break;
           fast_resume = pos + 1;
           continue;
         }
         // Optimize common case: unquoted field
         if (sonicsv_likely(c != quote_char && c != delimiter && c != '\n' && c != '\r')) {
           // Fast path: start of unquoted field - use SIMD to find end.
           //
           // In non-strict mode (the default), a quote character appearing
           // mid-unquoted-field has no semantic meaning — it's just a literal
           // byte. Searching for it adds a 4th comparison to the SIMD inner
           // loop and produces a non-conventional split (e.g., `abc"def`
           // becoming two fields). Skipping the quote in the search avoids
           // both. In strict mode, we still scan for it so the parser can
           // raise an error.
           const char *field_start = pos;
           // Resume a search the previous call already ran over this field.
           const char *search = pos;
           if (sonicsv_unlikely(p->scan_resume > 0)) {
             search = pos + (p->scan_resume < (size_t)(end - pos) ? p->scan_resume : (size_t)(end - pos));
             p->scan_resume = 0;
           }
           csv_search_result_t res;
           if (sonicsv_unlikely(p->options.strict_mode)) {
             res = csv_find_special_char_with_parser(p, search, end - search, delimiter, quote_char, '\n', '\r');
           } else {
             const char *found = csv_find_delim_or_newline(search, end - search, delimiter, p->simd_features);
             res.pos = found;
             res.offset = found ? (size_t)(found - pos) : (size_t)(end - pos);
           }
 
           if (res.pos == NULL) {
             if (is_final) {
               // Add final field and finish row
               if (sonicsv_unlikely((err = add_field(p, field_start, end - field_start, false)) != CSV_OK)) break;
               pos = end;
               if (sonicsv_unlikely((err = finish_row(p)) != CSV_OK)) break;
             } else {
               // Need more data - save state. Stabilize any pending fields
               // whose `data` lies in the buffer we're about to mutate, so
               // their content survives the memmove/realloc. Two distinct
               // buffers may need protection:
               //   - `buf` (the source we're saving from — either
               //     unparsed_buffer about to be memmove'd, or the user's
               //     chunk that goes out of scope on return)
               //   - `unparsed_buffer` itself when `buf` is the user's chunk:
               //     its contents are about to be overwritten by the memcpy.
               size_t consumed = field_start - buf;
               size_t remaining = end - field_start;
               if (sonicsv_unlikely(remaining > p->options.max_field_size)) {
                 err = report_error(p, CSV_ERROR_FIELD_TOO_LARGE, "Field size exceeds max_field_size");
                 break;
               }

               if (sonicsv_unlikely((err = csv_stabilize_pending_fields(p, buf, end)) != CSV_OK))
                 return err;
               if (buf != p->unparsed_buffer && p->unparsed_buffer) {
                 if (sonicsv_unlikely((err = csv_stabilize_pending_fields(p, p->unparsed_buffer,
                                                                          p->unparsed_buffer + p->unparsed_capacity)) != CSV_OK))
                   return err;
               }

               if (buf == p->unparsed_buffer) {
                 memmove(p->unparsed_buffer, field_start, remaining);
               } else {
                 if (sonicsv_unlikely(ensure_capacity_relocate_fields(&p->unparsed_buffer,
                                                                      &p->unparsed_capacity,
                                                                      remaining, p) != CSV_OK))
                   return CSV_ERROR_OUT_OF_MEMORY;
                 memcpy(p->unparsed_buffer, field_start, remaining);
               }
               p->unparsed_size = remaining;
               p->scan_resume = remaining;
               p->stats.total_bytes_processed = original_bytes_processed + consumed;
               return CSV_OK;
             }
           } else {
             pos = res.pos;
 
             // Add the field
             if (sonicsv_unlikely((err = add_field(p, field_start, pos - field_start, false)) != CSV_OK)) break;
 
             // Handle what we found
             c = *pos;
             if (c == delimiter) {
               pos++;
             } else if (c == '\n') {
               pos++;
               if (sonicsv_unlikely((err = finish_row(p)) != CSV_OK)) break;
               p->current_row_start_offset = original_bytes_processed + (pos - buf);
             } else if (c == '\r') {
               pos++;
               if (pos < end && *pos == '\n') pos++; // Skip LF in CRLF
               else if (pos == end && !is_final) p->pending_lf_skip = true;
               if (sonicsv_unlikely((err = finish_row(p)) != CSV_OK)) break;
               p->current_row_start_offset = original_bytes_processed + (pos - buf);
             } else if (c == quote_char && p->options.strict_mode) {
               err = report_error(p, CSV_ERROR_PARSE_ERROR, "Quote character in unquoted field");
               break;
             }
           }
         } else if (c == quote_char) {
           p->state = CSV_STATE_IN_QUOTED_FIELD;
           p->field_buffer_pos = 0;
           pos++;
         } else if (c == delimiter) {
           if (sonicsv_unlikely((err = add_field(p, "", 0, false)) != CSV_OK)) break;
           pos++;
         } else if (c == '\n') {
           if (sonicsv_unlikely((err = add_field(p, "", 0, false)) != CSV_OK)) break;
           if (sonicsv_unlikely((err = finish_row(p)) != CSV_OK)) break;
           p->current_row_start_offset = original_bytes_processed + (pos + 1 - buf);
           pos++;
         } else if (c == '\r') {
           if (sonicsv_unlikely((err = add_field(p, "", 0, false)) != CSV_OK)) break;
           pos++;
           if (pos < end && *pos == '\n') pos++; // Skip LF in CRLF
           else if (pos == end && !is_final) p->pending_lf_skip = true;
           if (sonicsv_unlikely((err = finish_row(p)) != CSV_OK)) break;
           p->current_row_start_offset = original_bytes_processed + (pos - buf);
         }
         break;
 
       case CSV_STATE_IN_QUOTED_FIELD:
         {
           // Defer the copy: as long as field_buffer is empty (no `""` escape
           // hit yet) we can keep the field as a slice of the input buffer
           // and emit it via add_field_ref, skipping both the field_buffer
           // round-trip and the field_data_pool memcpy that add_field would
           // do for q=true. The input buffer (mmap'd file or parser-owned
           // unparsed_buffer) is stable for the duration of the row callback.
           const char *content_start = pos;
           const char *search = pos;
           if (sonicsv_unlikely(p->scan_resume > 0)) {
             search = pos + (p->scan_resume < (size_t)(end - pos) ? p->scan_resume : (size_t)(end - pos));
             p->scan_resume = 0;
           }
           const char *quote_pos = csv_find_single_char(search, end - search, quote_char);

           if (sonicsv_unlikely(!quote_pos)) {
             if (is_final) {
               if (sonicsv_unlikely(p->options.strict_mode)) {
                 err = report_error(p, CSV_ERROR_PARSE_ERROR, "Unclosed quoted field");
                 break;
               }
               // Non-strict: accept the unclosed field as-is.
               if (p->field_buffer_pos == 0) {
                 if (sonicsv_unlikely((err = add_field_ref(p, content_start, end - content_start, true)) != CSV_OK)) break;
               } else {
                 if (end > content_start) {
                   if (sonicsv_unlikely((err = append_to_field_buffer(p, content_start, end - content_start)) != CSV_OK)) break;
                 }
                 if (sonicsv_unlikely((err = add_field(p, p->field_buffer, p->field_buffer_pos, true)) != CSV_OK)) break;
                 p->field_buffer_pos = 0;
               }
               if (sonicsv_unlikely((err = finish_row(p)) != CSV_OK)) break;
               pos = end;
               p->state = CSV_STATE_FIELD_START;
             } else {
               // Streaming: the source buffer is about to be invalidated, so
               // any held-back zero-copy slice must be flushed into the
               // parser-owned unparsed_buffer. Pending fields previously
               // emitted via add_field_ref also reference this buffer and
               // must be stabilized before the memmove/realloc. See the
               // FIELD_START partial-save path above for the two-range
               // rationale.
               size_t consumed = content_start - buf;
               size_t remaining = end - content_start;
               if (sonicsv_unlikely(remaining + p->field_buffer_pos > p->options.max_field_size)) {
                 err = report_error(p, CSV_ERROR_FIELD_TOO_LARGE, "Field size exceeds max_field_size");
                 break;
               }

               if (sonicsv_unlikely((err = csv_stabilize_pending_fields(p, buf, end)) != CSV_OK))
                 return err;
               if (buf != p->unparsed_buffer && p->unparsed_buffer) {
                 if (sonicsv_unlikely((err = csv_stabilize_pending_fields(p, p->unparsed_buffer,
                                                                          p->unparsed_buffer + p->unparsed_capacity)) != CSV_OK))
                   return err;
               }

               if (sonicsv_likely(buf == p->unparsed_buffer)) {
                 memmove(p->unparsed_buffer, content_start, remaining);
               } else {
                 if (sonicsv_unlikely(ensure_capacity_relocate_fields(&p->unparsed_buffer,
                                                                      &p->unparsed_capacity,
                                                                      remaining, p) != CSV_OK))
                   return CSV_ERROR_OUT_OF_MEMORY;
                 memcpy(p->unparsed_buffer, content_start, remaining);
               }
               p->unparsed_size = remaining;
               p->scan_resume = remaining;
               p->stats.total_bytes_processed = original_bytes_processed + consumed;
               return CSV_OK;
             }
             break;
           }

           // `""` escape: flush content_start..quote_pos+1 (keeps one of the
           // pair) into field_buffer; once we do this, zero-copy is off for
           // this field.
           if (sonicsv_unlikely(p->options.double_quote && quote_pos + 1 < end && quote_pos[1] == quote_char)) {
             if (sonicsv_unlikely((err = append_to_field_buffer(p, content_start, quote_pos - content_start + 1)) != CSV_OK)) break;
             pos = quote_pos + 2;
             break;  // remain in IN_QUOTED_FIELD; outer loop continues scanning
           }

           // Closing quote. Look ahead one byte to keep the common
           // quote-then-delim/newline case eagerly emittable (zero-copy when
           // field_buffer is empty). Whitespace, malformed input, or
           // end-of-buffer-not-final fall through to QUOTE_IN_QUOTED_FIELD
           // for resolution and require the data to be in field_buffer.
           const char *qend = quote_pos;
           const char *next = quote_pos + 1;
           const bool zerocopy = (p->field_buffer_pos == 0);
           const size_t qsize = (size_t)(qend - content_start);

           if (next < end) {
             char nc = *next;
             if (sonicsv_likely(nc == delimiter)) {
               if (zerocopy) {
                 if (sonicsv_unlikely((err = add_field_ref(p, content_start, qsize, true)) != CSV_OK)) break;
               } else {
                 if (qsize > 0) { if (sonicsv_unlikely((err = append_to_field_buffer(p, content_start, qsize)) != CSV_OK)) break; }
                 if (sonicsv_unlikely((err = add_field(p, p->field_buffer, p->field_buffer_pos, true)) != CSV_OK)) break;
                 p->field_buffer_pos = 0;
               }
               pos = next + 1;
               p->state = CSV_STATE_FIELD_START;
               break;
             }
             if (nc == '\n') {
               if (zerocopy) {
                 if (sonicsv_unlikely((err = add_field_ref(p, content_start, qsize, true)) != CSV_OK)) break;
               } else {
                 if (qsize > 0) { if (sonicsv_unlikely((err = append_to_field_buffer(p, content_start, qsize)) != CSV_OK)) break; }
                 if (sonicsv_unlikely((err = add_field(p, p->field_buffer, p->field_buffer_pos, true)) != CSV_OK)) break;
                 p->field_buffer_pos = 0;
               }
               pos = next + 1;
               if (sonicsv_unlikely((err = finish_row(p)) != CSV_OK)) break;
               p->state = CSV_STATE_FIELD_START;
               p->current_row_start_offset = original_bytes_processed + (pos - buf);
               break;
             }
             if (nc == '\r') {
               if (zerocopy) {
                 if (sonicsv_unlikely((err = add_field_ref(p, content_start, qsize, true)) != CSV_OK)) break;
               } else {
                 if (qsize > 0) { if (sonicsv_unlikely((err = append_to_field_buffer(p, content_start, qsize)) != CSV_OK)) break; }
                 if (sonicsv_unlikely((err = add_field(p, p->field_buffer, p->field_buffer_pos, true)) != CSV_OK)) break;
                 p->field_buffer_pos = 0;
               }
               pos = next + 1;
               if (pos < end && *pos == '\n') pos++;
               else if (pos == end && !is_final) p->pending_lf_skip = true;
               if (sonicsv_unlikely((err = finish_row(p)) != CSV_OK)) break;
               p->state = CSV_STATE_FIELD_START;
               p->current_row_start_offset = original_bytes_processed + (pos - buf);
               break;
             }
           } else if (is_final) {
             // Closing quote is the last byte of input.
             if (zerocopy) {
               if (sonicsv_unlikely((err = add_field_ref(p, content_start, qsize, true)) != CSV_OK)) break;
             } else {
               if (qsize > 0) { if (sonicsv_unlikely((err = append_to_field_buffer(p, content_start, qsize)) != CSV_OK)) break; }
               if (sonicsv_unlikely((err = add_field(p, p->field_buffer, p->field_buffer_pos, true)) != CSV_OK)) break;
               p->field_buffer_pos = 0;
             }
             if (sonicsv_unlikely((err = finish_row(p)) != CSV_OK)) break;
             pos = end;
             p->state = CSV_STATE_FIELD_START;
             break;
           }

           // Rare disposition (whitespace, malformed, or buffer-boundary
           // continuation): flush content into field_buffer and let
           // QUOTE_IN_QUOTED_FIELD resolve it. From this point on the field
           // is no longer eligible for zero-copy.
           if (qsize > 0) {
             if (sonicsv_unlikely((err = append_to_field_buffer(p, content_start, qsize)) != CSV_OK)) break;
           }
           pos = next;
           p->state = CSV_STATE_QUOTE_IN_QUOTED_FIELD;
         }
         break;
 
       case CSV_STATE_QUOTE_IN_QUOTED_FIELD:
         if (c == delimiter) {
           if (sonicsv_unlikely((err = add_field(p, p->field_buffer, p->field_buffer_pos, true)) != CSV_OK)) break;
           p->state = CSV_STATE_FIELD_START;
           pos++;
         } else if (c == '\n') {
           if (sonicsv_unlikely((err = add_field(p, p->field_buffer, p->field_buffer_pos, true)) != CSV_OK)) break;
           if (sonicsv_unlikely((err = finish_row(p)) != CSV_OK)) break;
           p->state = CSV_STATE_FIELD_START;
           p->current_row_start_offset = original_bytes_processed + (pos + 1 - buf);
           pos++;
         } else if (c == '\r') {
           if (sonicsv_unlikely((err = add_field(p, p->field_buffer, p->field_buffer_pos, true)) != CSV_OK)) break;
           pos++;
           if (pos < end && *pos == '\n') pos++; // Skip LF in CRLF
           else if (pos == end && !is_final) p->pending_lf_skip = true;
           if (sonicsv_unlikely((err = finish_row(p)) != CSV_OK)) break;
           p->state = CSV_STATE_FIELD_START;
           p->current_row_start_offset = original_bytes_processed + (pos - buf);
         } else if (c == ' ' || c == '\t') {
           pos++;
         } else if (c == quote_char && p->options.double_quote) {
           // Escaped-quote pair `""` split across chunk boundary: the first
           // quote was consumed as a (provisional) closing quote at the end
           // of the previous chunk, leaving us in QUOTE_IN_QUOTED_FIELD with
           // the held quote in field_buffer. Now that we see the second one,
           // collapse them to a single literal quote and resume in-quoted.
           if (sonicsv_unlikely((err = append_to_field_buffer(p, &quote_char, 1)) != CSV_OK)) break;
           p->state = CSV_STATE_IN_QUOTED_FIELD;
           pos++;
         } else if (p->options.strict_mode) {
           err = report_error(p, CSV_ERROR_PARSE_ERROR, "Unexpected character after closing quote");
           break;
         } else {
           if (sonicsv_unlikely((err = append_to_field_buffer(p, &quote_char, 1)) != CSV_OK)) break;
           if (sonicsv_unlikely((err = append_to_field_buffer(p, &c, 1)) != CSV_OK)) break;
           p->state = CSV_STATE_IN_QUOTED_FIELD;
           pos++;
         }
         break;
     }
   }
 
   // End of input: flush the row in progress according to where the input
   // stopped.
   if (is_final && err == CSV_OK) {
     switch (p->state) {
       case CSV_STATE_FIELD_START:
         // A pending row here means the input ended right after a delimiter:
         // the row has a trailing empty field (`a,b,` is three fields, the
         // same as `a,b,\n`).
         if (p->num_fields > 0) {
           err = add_field(p, "", 0, false);
           if (err == CSV_OK) err = finish_row(p);
         }
         break;
       case CSV_STATE_IN_QUOTED_FIELD:
         // Input ended inside a quoted field with nothing left to scan
         // (e.g. right after the opening quote or after a `""` pair).
         if (p->options.strict_mode) {
           err = report_error(p, CSV_ERROR_PARSE_ERROR, "Unclosed quoted field");
           break;
         }
         /* fallthrough */
       case CSV_STATE_QUOTE_IN_QUOTED_FIELD:
         // The closing quote (plus optional trailing blanks) ended the input.
         err = p->field_buffer_pos > 0 ? add_field(p, p->field_buffer, p->field_buffer_pos, true)
                                       : add_field_ref(p, "", 0, true);
         p->field_buffer_pos = 0;
         if (err == CSV_OK) err = finish_row(p);
         p->state = CSV_STATE_FIELD_START;
         break;
     }
   }

   // Update statistics
   p->stats.total_bytes_processed = original_bytes_processed + (pos - buf);

   // Clear unparsed buffer if we consumed everything
   if (buf == p->unparsed_buffer && pos == end) {
     p->unparsed_size = 0;
   }

   // Stabilize fields when a chunk consumed all its bytes but a row is still
   // in progress (e.g., chunk ended exactly after a delimiter). The
   // partial-save branches above only fire when find() returns NULL on a
   // pending unquoted field; they don't catch the case where parsing
   // completed cleanly but no row terminator was hit. Without this, the
   // emitted fields' `data` pointers would dangle into a buffer that goes
   // out of scope (user's chunk) or gets overwritten on the next call
   // (unparsed_buffer).
   if (!is_final && err == CSV_OK && p->num_fields > 0) {
     csv_error_t serr = csv_stabilize_pending_fields(p, buf, end);
     if (serr != CSV_OK) return serr;
     if (buf != p->unparsed_buffer && p->unparsed_buffer) {
       serr = csv_stabilize_pending_fields(p, p->unparsed_buffer,
                                           p->unparsed_buffer + p->unparsed_capacity);
       if (serr != CSV_OK) return serr;
     }
   }

   return err;
 }
 
 // --- Public API Implementation ---
 SONICSV_API csv_parse_options_t csv_default_options(void) {
     // No environment-variable lookups: a default-options helper should be
     // deterministic and side-effect-free. Parallel parsing is opt-in
     // (enable_parallel = false); num_threads only matters when it is set.
     csv_parse_options_t opts;
     memset(&opts, 0, sizeof(opts));
     opts.delimiter = ',';
     opts.quote_char = '"';
     opts.double_quote = true;
     opts.trim_whitespace = false;
     opts.ignore_empty_lines = true;
     opts.strict_mode = false;
     opts.max_field_size = 10 * 1024 * 1024;
     opts.max_row_size = 100 * 1024 * 1024;
     opts.buffer_size = 64 * 1024;
     opts.max_memory_kb = 0;
     opts.current_memory = 0;
     opts.disable_mmap = false;
     opts.num_threads = 1;
     opts.enable_parallel = false;
     opts.parallel_unordered = false;
     opts.enable_prefetch = true;
     opts.prefetch_distance = SONICSV_PREFETCH_DISTANCE;
     opts.force_alignment = true;
     return opts;
 }
 
 SONICSV_API const char *csv_error_string(csv_error_t error) {
   switch (error) {
     case CSV_OK: return "Success";
     case CSV_ERROR_INVALID_ARGS: return "Invalid arguments";
     case CSV_ERROR_OUT_OF_MEMORY: return "Out of memory";
     case CSV_ERROR_PARSE_ERROR: return "Parse error";
     case CSV_ERROR_FIELD_TOO_LARGE: return "Field too large";
     case CSV_ERROR_ROW_TOO_LARGE: return "Row too large";
     case CSV_ERROR_IO_ERROR: return "I/O error";
     default: return "Unknown error";
   }
 }
 
 SONICSV_API csv_parser_t *csv_parser_create(const csv_parse_options_t *options) {
   csv_parser_t *p = (csv_parser_t *)csv_aligned_alloc(sizeof(csv_parser_t), 64);
   if (!p) return NULL;
 
   memset(p, 0, sizeof(csv_parser_t));
   p->options = options ? *options : csv_default_options();
   p->state = CSV_STATE_FIELD_START;
   p->instance_id = atomic_fetch_add_explicit(&g_next_parser_id, 1, memory_order_relaxed);
  
  // Explicitly initialize all pointer fields to NULL
  p->unparsed_buffer = NULL;
  p->fields = NULL;
  p->field_buffer = NULL;
  p->field_data_pool = NULL;
  p->row_callback = NULL;
  p->row_callback_data = NULL;
  p->error_callback = NULL;
  p->error_callback_data = NULL;
  
  // Initialize all size fields to 0
  p->unparsed_size = 0;
  p->unparsed_capacity = 0;
  p->fields_capacity = 0;
  p->num_fields = 0;
  p->field_buffer_capacity = 0;
  p->field_buffer_pos = 0;
  p->field_data_pool_size = 0;
  p->field_data_pool_capacity = 0;
  p->peak_memory = 0;
  p->current_row_start_offset = 0;
  p->sum_field_size = 0;
  p->sum_row_size = 0;
  p->current_row_size = 0;
  p->simd_features = csv_get_simd_features();
  p->pending_lf_skip = false;

  // Initialize stats structure and start_time
  memset(&p->stats, 0, sizeof(csv_stats_t));
  memset(&p->start_time, 0, sizeof(struct timespec));

   if (ensure_capacity((void**)&p->fields, &p->fields_capacity, CSV_INITIAL_FIELD_CAPACITY, sizeof(csv_field_t), p) != CSV_OK) {
     csv_parser_destroy(p);
     return NULL;
   }

   csv_clock_now(&p->start_time);
   return p;
 }
 
 SONICSV_API void csv_parser_destroy(csv_parser_t *p) {
   if (!p) return;
   csv_aligned_free(p->fields);
   csv_aligned_free(p->field_buffer);
   csv_aligned_free(p->unparsed_buffer);
   csv_aligned_free(p->field_data_pool);
   csv_aligned_free(p);
 }
 
 SONICSV_API csv_error_t csv_parser_reset(csv_parser_t *p) {
   if (!p) return CSV_ERROR_INVALID_ARGS;
   p->state = CSV_STATE_FIELD_START;
   p->num_fields = 0;
   p->field_buffer_pos = 0;
   p->unparsed_size = 0;
   p->field_data_pool_size = 0;
   p->current_row_start_offset = 0;
   p->sum_field_size = 0;
   p->sum_row_size = 0;
   p->current_row_size = 0;
   p->simd_features = csv_get_simd_features();
   p->pending_lf_skip = false;
   p->bom_done = false;
   p->bom_matched = 0;
   p->scan_resume = 0;
   // Keep SIMD cache initialized across resets
   memset(&p->stats, 0, sizeof(p->stats));
   csv_clock_now(&p->start_time);
   return CSV_OK;
 }
 
 SONICSV_API void csv_parser_set_row_callback(csv_parser_t *p, csv_row_callback_t cb, void *ud) {
   if (!p) return;
   p->row_callback = cb;
   p->row_callback_data = ud;
 }
 
 SONICSV_API void csv_parser_set_error_callback(csv_parser_t *p, csv_error_callback_t cb, void *ud) {
   if (!p) return;
   p->error_callback = cb;
   p->error_callback_data = ud;
 }
 
#if SONICSV_PARALLEL_SUPPORTED
// ---------------------------------------------------------------------------
// Parallel parsing (options.enable_parallel)
//
// Used for csv_parse_buffer(..., is_final=true) on a parser at a clean row
// boundary (which includes csv_parse_file and csv_parse_string) when the input
// is at least SONICSV_PARALLEL_MIN_BYTES. Worker threads parse chunks of the
// input with private parsers; the calling thread delivers the collected rows
// in input order. Results are those of the sequential parse.
//
// Chunks. The input is cut into nominal segments; task k handles segment k:
//   1. Count the quote characters in the segment and note, for each quote
//      parity relative to the segment start, the first LF at that parity.
//      Publish the count's parity.
//   2. Wait for the counts of the earlier segments (fast: they are counted
//      before being parsed). Their parity says whether the segment starts
//      inside quotes, which selects the candidate LF: the chunk starts just
//      past it. No candidate: the segment belongs to the previous chunk.
//   3. Find the chunk's end the same way in the following segment(s) and
//      parse [start, end) with is_final=false (true for the last chunk), on
//      a parser whose BOM is decided and whose byte counter starts at the
//      chunk start, so row offsets come out absolute. Step 1 has just pulled
//      the segment into this core's cache.
//   A collecting row callback stores each row compactly (see csv_par_row_t)
//   with copies of field data that doesn't point into the input (unescaped
//   copies, which the parser reuses after each row). At most WINDOW tasks per
//   worker are in flight ahead of delivery, which bounds memory.
// Validation. The first chunk starts at a true row boundary. If chunk k
//   starts at one and its parser ends in FIELD_START with nothing pending,
//   the next chunk starts at one too (the chunk parse equals the sequential
//   parse of that range). Quote parity can be wrong — a literal quote inside
//   an unquoted field (non-strict mode) flips it — so a chunk that errors or
//   ends anywhere else stops the pipeline: rows before it are delivered and
//   the caller's parser parses the rest sequentially. That also reports any
//   parse error exactly as the sequential parse would (same rows before it,
//   message, row number and return code).
//
// Stats: rows, fields, bytes and size sums come from the chunk parsers; the
// fast path and the state machine count them identically, so the totals
// match the sequential parse.
// ---------------------------------------------------------------------------

#define CSV_PAR_NONE SIZE_MAX

// Test instrumentation (tests/fuzzer only): how parallel parses went. Only
// the calling thread updates it.
#ifdef SONICSV_PARALLEL_TEST_HOOKS
typedef struct {
    size_t runs;              // parallel parses that started workers
    size_t chunks;            // chunks handed to the calling thread
    size_t chunks_delivered;  // chunks delivered from workers
    size_t fallbacks;         // parses that finished sequentially from some chunk
} csv_par_test_stats_t;
static csv_par_test_stats_t csv_par_test_stats;
#define CSV_PAR_TEST_HOOK(stmt) do { stmt; } while (0)
#else
#define CSV_PAR_TEST_HOOK(stmt) ((void)0)
#endif

typedef struct {
    size_t quotes;   // quote characters scanned (only the parity is used)
    size_t cand[2];  // index just past the first LF at relative quote parity 0/1, or CSV_PAR_NONE
} csv_par_seg_t;

// Rows are stored compactly (8 bytes per field instead of a 24-byte
// csv_field_t), which cuts the memory held by chunks in flight to a third;
// the calling thread expands each row into a reused csv_field_t array.
typedef struct {
    uint32_t off;         // row start, relative to the chunk start
    uint32_t num_fields;
} csv_par_row_t;

typedef struct {
    uint32_t off;         // data offset: from the chunk start, or into the slot's copy buffer
    uint32_t meta;        // size << 2 | in_copy << 1 | quoted
} csv_par_field_t;

#define CSV_PAR_MAX_FIELD ((size_t)0x3FFFFFFF)
#define CSV_PAR_MAX_SPAN ((size_t)0xFFFFFFFF)

// One task's result. Slots are reused round-robin (task k uses slot
// k % window) and keep their buffers between tasks.
typedef struct {
    csv_par_row_t *rows;
    size_t nrows, rows_cap;
    csv_par_field_t *fields;
    size_t nfields, fields_cap;
    size_t max_fields;    // widest row
    char *copy;           // field data that doesn't point into the input
    size_t copy_len, copy_cap;
    const char *chunk;    // this chunk's input range: field data inside it is stable
    size_t chunk_len;
    uint64_t chunk_abs;   // absolute offset of chunk[0]
    size_t lo, hi;        // the chunk: buf[lo, hi)
    bool collect;         // store rows (the caller has a row callback)
    bool oom;
    bool done;            // result ready (guarded by the context mutex)
    bool empty;           // the segment has no chunk start (it belongs to an earlier chunk)
    bool clean;           // parsed without error and ended at a row boundary
    uint64_t rows_parsed, fields_parsed, sum_field_size, sum_row_size, row_start_offset;
} csv_par_slot_t;

// One task's outcome in parallel_unordered mode (guarded by the context mutex).
typedef struct {
    bool done;            // parsed (or skipped because the pipeline stopped)
    bool ok;              // usable: an empty segment or a clean chunk
    bool empty;
    size_t hi;
    uint64_t rows_before; // rows in the tasks before this one, known once the chain reaches it
    uint64_t rows, fields, sum_field_size, sum_row_size, row_start_offset;
} csv_par_res_t;

typedef struct {
    const char *buf;
    size_t sz, start;     // input; parsing starts at `start` (after a BOM)
    uint64_t base;        // absolute offset of buf[0]
    char quote;
    uint32_t simd_features;
    size_t seg_bytes, nseg;
    // Quote parity, guarded by the mutex: seg_odd[j] once scanned[j];
    // start_odd[j] (parity at the start of segment j) for j <= parity_known.
    uint8_t *seg_odd, *scanned, *start_odd;
    size_t parity_known;
    csv_par_slot_t *slots;
    size_t window, task_next, delivered;
    bool stop;
    // parallel_unordered: the workers deliver their own chunks.
    bool unordered;
    csv_row_callback_t cb;
    void *ud;
    uint64_t rows_base;   // rows parsed before this parse
    csv_par_res_t *res;   // one per task
    size_t chain;         // tasks [0, chain) are parsed and usable
    bool broken;          // task `chain` is done and unusable
    csv_mutex_t mu;
    csv_cond_t cv_work;  // workers: parity known, window space, chain advanced, stop
    csv_cond_t cv_done;  // caller: a task finished
} csv_par_ctx_t;

typedef struct {
    csv_par_ctx_t *ctx;
    csv_parser_t *parser;
    csv_thread_t tid;
    // parallel_unordered: the worker's index, its own result slot and the
    // row it delivers (reused, like the parser's).
    unsigned index;
    csv_par_slot_t slot;
    csv_field_t *fields;
    size_t fields_cap;
} csv_par_worker_t;

// Bit i of the result = parity of the set bits 0..i of x.
static sonicsv_always_inline uint64_t csv_par_prefix_xor(uint64_t x) {
#if defined(HAVE_NEON) || defined(HAVE_SSE4_2)
    return csv_prefix_xor64(x);
#else
    x ^= x << 1;
    x ^= x << 2;
    x ^= x << 4;
    x ^= x << 8;
    x ^= x << 16;
    x ^= x << 32;
    return x;
#endif
}

#if defined(HAVE_NEON) && SONICSV_LITTLE_ENDIAN
#define CSV_PAR_BLOCK64 1
static sonicsv_always_inline void csv_par_block_masks(const char *p, char quote,
                                                      uint64_t *qm, uint64_t *lm) {
    static const uint8_t bit_tbl[16] = {1, 2, 4, 8, 16, 32, 64, 128, 1, 2, 4, 8, 16, 32, 64, 128};
    const uint8x16_t bits = vld1q_u8(bit_tbl);
    const uint8_t *s = (const uint8_t *)p;
    const uint8x16_t vq = vdupq_n_u8((uint8_t)quote), vl = vdupq_n_u8('\n');
    const uint8x16_t a = vld1q_u8(s), b = vld1q_u8(s + 16), c = vld1q_u8(s + 32), d = vld1q_u8(s + 48);
    const uint8x16_t fq = csv_neon_fold32_w(vceqq_u8(a, vq), vceqq_u8(b, vq),
                                            vceqq_u8(c, vq), vceqq_u8(d, vq), bits);
    if (lm) {
        const uint8x16_t fl = csv_neon_fold32_w(vceqq_u8(a, vl), vceqq_u8(b, vl),
                                                vceqq_u8(c, vl), vceqq_u8(d, vl), bits);
        const uint8x16_t both = vpaddq_u8(fq, fl);
        *qm = vgetq_lane_u64(vreinterpretq_u64_u8(both), 0);
        *lm = vgetq_lane_u64(vreinterpretq_u64_u8(both), 1);
    } else {
        *qm = vgetq_lane_u64(vreinterpretq_u64_u8(vpaddq_u8(fq, fq)), 0);
    }
}
#elif defined(HAVE_SSE4_2)
#define CSV_PAR_BLOCK64 1
// SSE2 is part of the x86-64 baseline.
static sonicsv_always_inline void csv_par_block_masks(const char *p, char quote,
                                                      uint64_t *qm, uint64_t *lm) {
    const __m128i vq = _mm_set1_epi8(quote), vl = _mm_set1_epi8('\n');
    uint64_t q = 0, l = 0;
    for (int i = 0; i < 4; i++) {
        __m128i v = _mm_loadu_si128((const __m128i *)(const void *)(p + 16 * i));
        q |= (uint64_t)(uint32_t)_mm_movemask_epi8(_mm_cmpeq_epi8(v, vq)) << (16 * i);
        if (lm) l |= (uint64_t)(uint32_t)_mm_movemask_epi8(_mm_cmpeq_epi8(v, vl)) << (16 * i);
    }
    *qm = q;
    if (lm) *lm = l;
}
#endif

#ifdef HAVE_SSE4_2
#ifdef HAVE_AVX512
SONICSV_TARGET("avx512f,avx512bw,popcnt")
static sonicsv_noinline sonicsv_hot unsigned csv_par_parity_avx512(
    const char *buf, size_t *io_i, size_t hi, char quote) {
    size_t i = *io_i;
    const __m512i vq = _mm512_set1_epi8(quote);
    uint64_t m0 = 0, m1 = 0, m2 = 0, m3 = 0;
    for (; i + 256 <= hi; i += 256) {
        m0 ^= (uint64_t)_mm512_cmpeq_epi8_mask(_mm512_loadu_si512((const void *)(buf + i)), vq);
        m1 ^= (uint64_t)_mm512_cmpeq_epi8_mask(_mm512_loadu_si512((const void *)(buf + i + 64)), vq);
        m2 ^= (uint64_t)_mm512_cmpeq_epi8_mask(_mm512_loadu_si512((const void *)(buf + i + 128)), vq);
        m3 ^= (uint64_t)_mm512_cmpeq_epi8_mask(_mm512_loadu_si512((const void *)(buf + i + 192)), vq);
    }
    uint64_t m = (m0 ^ m1) ^ (m2 ^ m3);
    for (; i + 64 <= hi; i += 64) {
        m ^= (uint64_t)_mm512_cmpeq_epi8_mask(_mm512_loadu_si512((const void *)(buf + i)), vq);
    }
    *io_i = i;
    return (unsigned)csv_popcount64(m) & 1u;
}
#endif

#ifdef HAVE_AVX2
SONICSV_TARGET("avx2,popcnt")
static sonicsv_noinline sonicsv_hot unsigned csv_par_parity_avx2(
    const char *buf, size_t *io_i, size_t hi, char quote) {
    size_t i = *io_i;
    const __m256i vq = _mm256_set1_epi8(quote);
    __m256i p0 = _mm256_setzero_si256(), p1 = _mm256_setzero_si256(),
            p2 = _mm256_setzero_si256(), p3 = _mm256_setzero_si256();
    for (; i + 128 <= hi; i += 128) {
        p0 = _mm256_xor_si256(p0, _mm256_cmpeq_epi8(_mm256_loadu_si256((const __m256i *)(const void *)(buf + i)), vq));
        p1 = _mm256_xor_si256(p1, _mm256_cmpeq_epi8(_mm256_loadu_si256((const __m256i *)(const void *)(buf + i + 32)), vq));
        p2 = _mm256_xor_si256(p2, _mm256_cmpeq_epi8(_mm256_loadu_si256((const __m256i *)(const void *)(buf + i + 64)), vq));
        p3 = _mm256_xor_si256(p3, _mm256_cmpeq_epi8(_mm256_loadu_si256((const __m256i *)(const void *)(buf + i + 96)), vq));
    }
    __m256i px = _mm256_xor_si256(_mm256_xor_si256(p0, p1), _mm256_xor_si256(p2, p3));
    for (; i + 32 <= hi; i += 32) {
        px = _mm256_xor_si256(px, _mm256_cmpeq_epi8(_mm256_loadu_si256((const __m256i *)(const void *)(buf + i)), vq));
    }
    *io_i = i;
    const uint32_t m = (uint32_t)_mm256_movemask_epi8(px);
    return (unsigned)csv_popcount64((uint64_t)m) & 1u;
}
#endif

#ifdef HAVE_AVX
SONICSV_TARGET("avx,popcnt")
static sonicsv_noinline sonicsv_hot unsigned csv_par_parity_avx(
    const char *buf, size_t *io_i, size_t hi, char quote) {
    size_t i = *io_i;
    const __m128i vq = _mm_set1_epi8(quote);
    __m128i p0 = _mm_setzero_si128(), p1 = _mm_setzero_si128(),
            p2 = _mm_setzero_si128(), p3 = _mm_setzero_si128();
    for (; i + 64 <= hi; i += 64) {
        p0 = _mm_xor_si128(p0, _mm_cmpeq_epi8(_mm_loadu_si128((const __m128i *)(const void *)(buf + i)), vq));
        p1 = _mm_xor_si128(p1, _mm_cmpeq_epi8(_mm_loadu_si128((const __m128i *)(const void *)(buf + i + 16)), vq));
        p2 = _mm_xor_si128(p2, _mm_cmpeq_epi8(_mm_loadu_si128((const __m128i *)(const void *)(buf + i + 32)), vq));
        p3 = _mm_xor_si128(p3, _mm_cmpeq_epi8(_mm_loadu_si128((const __m128i *)(const void *)(buf + i + 48)), vq));
    }
    *io_i = i;
    const __m128i px = _mm_xor_si128(_mm_xor_si128(p0, p1), _mm_xor_si128(p2, p3));
    const uint32_t m = (uint32_t)_mm_movemask_epi8(px);
    return (unsigned)csv_popcount64((uint64_t)m) & 1u;
}
#endif

SONICSV_TARGET("sse4.2,popcnt")
static sonicsv_noinline sonicsv_hot unsigned csv_par_parity_sse42(
    const char *buf, size_t *io_i, size_t hi, char quote) {
    size_t i = *io_i;
    const __m128i vq = _mm_set1_epi8(quote);
    __m128i p0 = _mm_setzero_si128(), p1 = _mm_setzero_si128(),
            p2 = _mm_setzero_si128(), p3 = _mm_setzero_si128();
    for (; i + 64 <= hi; i += 64) {
        p0 = _mm_xor_si128(p0, _mm_cmpeq_epi8(_mm_loadu_si128((const __m128i *)(const void *)(buf + i)), vq));
        p1 = _mm_xor_si128(p1, _mm_cmpeq_epi8(_mm_loadu_si128((const __m128i *)(const void *)(buf + i + 16)), vq));
        p2 = _mm_xor_si128(p2, _mm_cmpeq_epi8(_mm_loadu_si128((const __m128i *)(const void *)(buf + i + 32)), vq));
        p3 = _mm_xor_si128(p3, _mm_cmpeq_epi8(_mm_loadu_si128((const __m128i *)(const void *)(buf + i + 48)), vq));
    }
    *io_i = i;
    const __m128i px = _mm_xor_si128(_mm_xor_si128(p0, p1), _mm_xor_si128(p2, p3));
    const uint32_t m = (uint32_t)_mm_movemask_epi8(px);
    return (unsigned)csv_popcount64((uint64_t)m) & 1u;
}
#endif

// Scan [lo, hi): quote parity, and for each quote parity relative to lo the
// index just past the first LF at that parity. want = 0 or 1 stops once
// cand[want] is found (the parity is then partial); want = 2 scans it all.
static void csv_par_scan(const char *buf, size_t lo, size_t hi, char quote, int want,
                         uint32_t simd_features, csv_par_seg_t *out) {
    (void)simd_features;
    size_t i = lo, quotes = 0;
    size_t cand[2] = {CSV_PAR_NONE, CSV_PAR_NONE};
    uint64_t odd = 0;  // all ones while the quote count so far is odd
#ifdef CSV_PAR_BLOCK64
    // Until the wanted candidates are known: quote and LF masks per 64 bytes.
    for (; i + 64 <= hi; i += 64) {
        if (want == 2 ? (cand[0] != CSV_PAR_NONE && cand[1] != CSV_PAR_NONE)
                      : cand[want] != CSV_PAR_NONE)
            break;
        uint64_t qm, lm;
        csv_par_block_masks(buf + i, quote, &qm, &lm);
        const unsigned qcnt = qm ? (unsigned)csv_popcount64(qm) : 0u;
        quotes += qcnt;
        if (lm) {
            const uint64_t par = qm ? csv_par_prefix_xor(qm) ^ odd : odd;  // set: odd parity at that byte
            const uint64_t l0 = lm & ~par, l1 = lm & par;
            if (l0 && cand[0] == CSV_PAR_NONE) cand[0] = i + (size_t)sonicsv_ctz64(l0) + 1;
            if (l1 && cand[1] == CSV_PAR_NONE) cand[1] = i + (size_t)sonicsv_ctz64(l1) + 1;
        }
        odd ^= (uint64_t)0 - (uint64_t)(qcnt & 1u);
    }
    if (want < 2 && cand[want] != CSV_PAR_NONE) goto done;
    // Both candidates known: only the quote PARITY still matters!
    // XOR-accumulating compare masks across chunks runs at near memory
    // bandwidth with zero per-block movemask/popcount.
#if defined(HAVE_NEON) && SONICSV_LITTLE_ENDIAN
    if (i + 64 <= hi) {
        const uint8x16_t vq = vdupq_n_u8((uint8_t)quote);
        uint8x16_t p0 = vdupq_n_u8(0), p1 = vdupq_n_u8(0),
                   p2 = vdupq_n_u8(0), p3 = vdupq_n_u8(0);
        for (; i + 64 <= hi; i += 64) {
            const uint8_t *s = (const uint8_t *)(buf + i);
            p0 = veorq_u8(p0, vceqq_u8(vld1q_u8(s), vq));
            p1 = veorq_u8(p1, vceqq_u8(vld1q_u8(s + 16), vq));
            p2 = veorq_u8(p2, vceqq_u8(vld1q_u8(s + 32), vq));
            p3 = veorq_u8(p3, vceqq_u8(vld1q_u8(s + 48), vq));
        }
        const uint8x16_t px = veorq_u8(veorq_u8(p0, p1), veorq_u8(p2, p3));
        uint64_t x = vgetq_lane_u64(vreinterpretq_u64_u8(px), 0) ^
                     vgetq_lane_u64(vreinterpretq_u64_u8(px), 1);
        x ^= x >> 32;
        x ^= x >> 16;
        x ^= x >> 8;
        quotes += (size_t)(x & 1u);
        odd ^= (uint64_t)0 - (x & 1u);
    }
#elif defined(HAVE_SSE4_2)
    if (i + 64 <= hi) {
        unsigned pbit = 0;
#ifdef HAVE_AVX512
        if (simd_features & CSV_SIMD_AVX512) {
            pbit = csv_par_parity_avx512(buf, &i, hi, quote);
        } else
#endif
#ifdef HAVE_AVX2
        if (simd_features & CSV_SIMD_AVX2) {
            pbit = csv_par_parity_avx2(buf, &i, hi, quote);
        } else
#endif
#ifdef HAVE_AVX
        if (simd_features & CSV_SIMD_AVX) {
            pbit = csv_par_parity_avx(buf, &i, hi, quote);
        } else
#endif
        if (simd_features & CSV_SIMD_SSE4_2) {
            pbit = csv_par_parity_sse42(buf, &i, hi, quote);
        }
        quotes += pbit;
        odd ^= (uint64_t)0 - (uint64_t)pbit;
    }
#else
    for (; i + 64 <= hi; i += 64) {
        uint64_t qm;
        csv_par_block_masks(buf + i, quote, &qm, NULL);
        const unsigned qcnt = qm ? (unsigned)csv_popcount64(qm) : 0u;
        quotes += qcnt;
        odd ^= (uint64_t)0 - (uint64_t)(qcnt & 1u);
    }
#endif
#endif
    {
        size_t parity = (size_t)(odd & 1);
        for (; i < hi; i++) {
            const char ch = buf[i];
            if (ch == quote) {
                quotes++;
                parity ^= 1;
            } else if (ch == '\n' && cand[parity] == CSV_PAR_NONE) {
                cand[parity] = i + 1;
                if (want == (int)parity) break;
            }
        }
    }
#ifdef CSV_PAR_BLOCK64
done:
#endif
    out->quotes = quotes;
    out->cand[0] = cand[0];
    out->cand[1] = cand[1];
}

static sonicsv_always_inline size_t csv_par_seg_lo(const csv_par_ctx_t *c, size_t j) {
    return c->start + j * c->seg_bytes;
}
static sonicsv_always_inline size_t csv_par_seg_hi(const csv_par_ctx_t *c, size_t j) {
    return j + 1 == c->nseg ? c->sz : c->start + (j + 1) * c->seg_bytes;
}

static void csv_par_slot_free(csv_par_slot_t *s) {
    free(s->copy);
    free(s->rows);
    free(s->fields);
}

static bool csv_par_grow(void **p, size_t *cap, size_t need, size_t el) {
    size_t n = *cap ? *cap : 1024;
    while (n < need) {
        if (n > SIZE_MAX / 2 / el) return false;
        n *= 2;
    }
    void *q = realloc(*p, n * el);
    if (!q) return false;
    *p = q;
    *cap = n;
    return true;
}

// Worker row callback: store the row for in-order delivery.
static void csv_par_collect(const csv_row_t *row, void *ud) {
    csv_par_slot_t *s = (csv_par_slot_t *)ud;
    const size_t nf = row->num_fields;
    if (sonicsv_unlikely(s->oom)) return;
    if (sonicsv_unlikely(s->nrows == s->rows_cap) &&
        !csv_par_grow((void **)&s->rows, &s->rows_cap, s->nrows + 1, sizeof(csv_par_row_t))) {
        s->oom = true;
        return;
    }
    if (sonicsv_unlikely(s->nfields + nf > s->fields_cap) &&
        !csv_par_grow((void **)&s->fields, &s->fields_cap, s->nfields + nf, sizeof(csv_par_field_t))) {
        s->oom = true;
        return;
    }
    const csv_field_t *src = row->fields;
    csv_par_field_t *dst = s->fields + s->nfields;
    const uintptr_t base = (uintptr_t)s->chunk;
    const size_t len = s->chunk_len;
    for (size_t i = 0; i < nf; i++) {
        const size_t size = src[i].size;
        const uintptr_t rel = (uintptr_t)src[i].data - base;
        if (sonicsv_unlikely(size > CSV_PAR_MAX_FIELD)) {
            s->oom = true;  // too big for a compact record: parse sequentially
            return;
        }
        if (sonicsv_likely(rel <= len)) {
            dst[i].off = (uint32_t)rel;
            dst[i].meta = (uint32_t)(size << 2) | (uint32_t)src[i].quoted;
        } else {
            // Field data outside the input lives in parser buffers that are
            // reused after this callback: copy it (NUL-terminated, like the
            // parser's own copies).
            if (s->copy_len + size + 1 > s->copy_cap &&
                (s->copy_len + size + 1 > CSV_PAR_MAX_SPAN ||
                 !csv_par_grow((void **)&s->copy, &s->copy_cap, s->copy_len + size + 1, 1))) {
                s->oom = true;
                return;
            }
            if (size) memcpy(s->copy + s->copy_len, src[i].data, size);
            s->copy[s->copy_len + size] = '\0';
            dst[i].off = (uint32_t)s->copy_len;
            dst[i].meta = (uint32_t)(size << 2) | 2u | (uint32_t)src[i].quoted;
            s->copy_len += size + 1;
        }
    }
    if (nf > s->max_fields) s->max_fields = nf;
    s->rows[s->nrows].off = (uint32_t)(row->byte_offset - s->chunk_abs);
    s->rows[s->nrows].num_fields = (uint32_t)nf;
    s->nrows++;
    s->nfields += nf;
}

// Worker row callback when the caller has no row callback: count only.
static void csv_par_count(const csv_row_t *row, void *ud) {
    csv_par_slot_t *s = (csv_par_slot_t *)ud;
    s->nrows++;
    s->nfields += row->num_fields;
}

static void csv_par_parse_chunk(csv_par_ctx_t *c, csv_parser_t *w, csv_par_slot_t *s) {
    const size_t lo = s->lo, hi = s->hi;
    const bool last = hi == c->sz;
    s->nrows = 0;
    s->nfields = 0;
    s->max_fields = 0;
    s->copy_len = 0;
    s->chunk = c->buf + lo;
    s->chunk_len = hi - lo;
    s->chunk_abs = c->base + lo;
    s->oom = false;
    s->clean = false;
    // Offsets are 32-bit; a chunk with every segment boundary merged away
    // (no usable LF, e.g. CR-only line ends) is no better than sequential.
    if (hi - lo > CSV_PAR_MAX_SPAN || (lo == c->start && last)) return;
    // Pre-reserve slot buffers on first use to avoid repeated reallocs during the first chunk.
    if (s->collect) {
        const size_t est_rows = (hi - lo) / 64 + 64;
        const size_t est_fields = (hi - lo) / 16 + 256;
        if (s->rows_cap < est_rows) (void)csv_par_grow((void **)&s->rows, &s->rows_cap, est_rows, sizeof(csv_par_row_t));
        if (s->fields_cap < est_fields) (void)csv_par_grow((void **)&s->fields, &s->fields_cap, est_fields, sizeof(csv_par_field_t));
    }
    csv_parser_reset(w);
    w->simd_features = c->simd_features;
    w->bom_done = true;
    w->stats.total_bytes_processed = c->base + lo;
    w->current_row_start_offset = c->base + lo;
    csv_parser_set_row_callback(w, s->collect ? csv_par_collect : csv_par_count, s);
    const csv_error_t e = csv_parse_buffer(w, c->buf + lo, hi - lo, last);
    bool clean = e == CSV_OK && !s->oom && w->stats.total_bytes_processed == c->base + hi;
    if (clean && !last) {
        clean = w->state == CSV_STATE_FIELD_START && w->num_fields == 0 &&
                w->unparsed_size == 0 && !w->pending_lf_skip;
    }
    s->clean = clean;
    s->rows_parsed = w->stats.total_rows_parsed;
    s->fields_parsed = w->stats.total_fields_parsed;
    s->sum_field_size = w->sum_field_size;
    s->sum_row_size = w->sum_row_size;
    s->row_start_offset = w->current_row_start_offset;
}

// Task k: see "Chunks" above.
static void csv_par_task(csv_par_ctx_t *c, csv_parser_t *w, csv_par_slot_t *s, size_t k) {
    csv_par_seg_t seg;
    csv_par_scan(c->buf, csv_par_seg_lo(c, k), csv_par_seg_hi(c, k), c->quote, 2, c->simd_features, &seg);

    csv_mutex_lock(&c->mu);
    c->seg_odd[k] = (uint8_t)(seg.quotes & 1);
    c->scanned[k] = 1;
    if (c->parity_known == k) {
        while (c->parity_known < c->nseg && c->scanned[c->parity_known]) {
            c->start_odd[c->parity_known + 1] =
                (uint8_t)(c->start_odd[c->parity_known] ^ c->seg_odd[c->parity_known]);
            c->parity_known++;
        }
        csv_cond_broadcast(&c->cv_work);
    }
    while (c->parity_known < k && !c->stop) csv_cond_wait(&c->cv_work, &c->mu);
    const bool stop = c->stop;
    const unsigned odd = c->start_odd[k];
    csv_mutex_unlock(&c->mu);

    s->empty = false;
    s->clean = false;
    if (stop) return;

    // The chunk starts past the first LF outside quotes; the last chunk must
    // keep more than CSV_FAST_MIN_BYTES (see "Stats" above).
    size_t lo = c->start;
    if (k > 0) {
        lo = seg.cand[odd];
        if (lo == CSV_PAR_NONE || c->sz - lo <= CSV_FAST_MIN_BYTES) {
            s->empty = true;
            return;
        }
    }
    // It ends where the next chunk starts, by the same rule.
    size_t hi = c->sz;
    unsigned par = odd ^ (unsigned)(seg.quotes & 1);
    for (size_t j = k + 1; j < c->nseg; j++) {
        csv_par_seg_t next;
        csv_par_scan(c->buf, csv_par_seg_lo(c, j), csv_par_seg_hi(c, j), c->quote, (int)par, c->simd_features, &next);
        if (next.cand[par] != CSV_PAR_NONE) {
            // A candidate inside the tail means every later one is too.
            if (c->sz - next.cand[par] > CSV_FAST_MIN_BYTES) hi = next.cand[par];
            break;
        }
        par ^= (unsigned)(next.quotes & 1);  // not found: the whole segment was scanned
    }
    s->lo = lo;
    s->hi = hi;
    csv_par_parse_chunk(c, w, s);
}

static csv_thread_ret_t CSV_THREAD_CALL csv_par_thread(void *arg) {
    csv_par_worker_t *wk = (csv_par_worker_t *)arg;
    csv_par_ctx_t *c = wk->ctx;
    for (;;) {
        csv_mutex_lock(&c->mu);
        while (!c->stop && c->task_next < c->nseg && c->task_next >= c->delivered + c->window)
            csv_cond_wait(&c->cv_work, &c->mu);
        if (c->stop || c->task_next >= c->nseg) {
            csv_mutex_unlock(&c->mu);
            break;
        }
        const size_t k = c->task_next++;
        csv_mutex_unlock(&c->mu);
        csv_par_slot_t *s = &c->slots[k % c->window];
        csv_par_task(c, wk->parser, s, k);
        csv_mutex_lock(&c->mu);
        s->done = true;
        csv_cond_signal(&c->cv_done);
        csv_mutex_unlock(&c->mu);
    }
    return CSV_THREAD_RET_NULL;
}

// Expand the rows of a parsed chunk and pass them to the row callback.
// *row_number is the number of the last row delivered before the chunk.
static sonicsv_force_inline void csv_par_deliver(const csv_par_slot_t *s, csv_row_callback_t cb, void *ud,
                                                 csv_field_t *fields, uint64_t *row_number, unsigned worker) {
    const csv_par_field_t *f = s->fields;
    const csv_par_row_t *r = s->rows, *const re = s->rows + s->nrows;
    const char *const chunk = s->chunk, *const copy = s->copy;
    const uint64_t abs = s->chunk_abs;
    csv_row_t row;
    row.fields = fields;
    row.worker = worker;
    if (sonicsv_likely(s->copy_len == 0)) {
        for (; r < re; r++) {
            const size_t nf = r->num_fields;
            for (size_t i = 0; i < nf; i++) {
                const uint32_t m = f[i].meta;
                fields[i].data = chunk + f[i].off;
                fields[i].size = m >> 2;
                fields[i].quoted = (m & 1u) != 0;
            }
            f += nf;
            row.num_fields = nf;
            row.row_number = ++*row_number;
            row.byte_offset = (size_t)(abs + r->off);
            cb(&row, ud);
        }
    } else {
        for (; r < re; r++) {
            const size_t nf = r->num_fields;
            for (size_t i = 0; i < nf; i++) {
                const uint32_t m = f[i].meta;
                fields[i].data = ((m & 2u) ? copy : chunk) + f[i].off;
                fields[i].size = m >> 2;
                fields[i].quoted = (m & 1u) != 0;
            }
            f += nf;
            row.num_fields = nf;
            row.row_number = ++*row_number;
            row.byte_offset = (size_t)(abs + r->off);
            cb(&row, ud);
        }
    }
}

// Worker of parallel_unordered. It parses task k into its own slot, waits
// until every earlier task is known to be usable (see "Validation" above: only
// then is chunk k known to start at a row boundary, and the number of its
// first row known), then delivers the chunk's rows itself. One chunk per
// worker is in flight, which bounds memory.
static csv_thread_ret_t CSV_THREAD_CALL csv_par_thread_unordered(void *arg) {
    csv_par_worker_t *wk = (csv_par_worker_t *)arg;
    csv_par_ctx_t *c = wk->ctx;
    csv_par_slot_t *s = &wk->slot;
    for (;;) {
        csv_mutex_lock(&c->mu);
        if (c->stop || c->task_next >= c->nseg) {
            csv_mutex_unlock(&c->mu);
            break;
        }
        const size_t k = c->task_next++;
        csv_mutex_unlock(&c->mu);
        csv_par_task(c, wk->parser, s, k);
        bool ok = s->empty || s->clean;
        if (ok && !s->empty && c->cb && s->max_fields > wk->fields_cap) {
            csv_field_t *grown = (csv_field_t *)realloc(wk->fields, s->max_fields * sizeof(csv_field_t));
            if (grown) {
                wk->fields = grown;
                wk->fields_cap = s->max_fields;
            } else {
                ok = false;  // the sequential parse takes it from here
            }
        }
        csv_par_res_t *r = &c->res[k];
        csv_mutex_lock(&c->mu);
        r->ok = ok;
        r->empty = s->empty;
        if (ok && !s->empty) {
            r->hi = s->hi;
            r->rows = s->rows_parsed;
            r->fields = s->fields_parsed;
            r->sum_field_size = s->sum_field_size;
            r->sum_row_size = s->sum_row_size;
            r->row_start_offset = s->row_start_offset;
        }
        r->done = true;
        while (!c->broken && c->chain < c->nseg && c->res[c->chain].done) {
            const csv_par_res_t *h = &c->res[c->chain];
            if (!h->ok) {
                c->broken = true;
                c->stop = true;
                break;
            }
            if (c->chain + 1 < c->nseg) c->res[c->chain + 1].rows_before = h->rows_before + h->rows;
            c->chain++;
        }
        csv_cond_broadcast(&c->cv_work);
        while (c->chain <= k && !c->broken) csv_cond_wait(&c->cv_work, &c->mu);
        const bool deliver = c->chain > k && !s->empty && c->cb;
        uint64_t row_number = c->rows_base + r->rows_before;
        csv_mutex_unlock(&c->mu);
        if (deliver) csv_par_deliver(s, c->cb, c->ud, wk->fields, &row_number, wk->index);
    }
    return CSV_THREAD_RET_NULL;
}

static bool csv_parallel_eligible(const csv_parser_t *p) {
    const char d = p->options.delimiter, q = p->options.quote_char;
    return p->state == CSV_STATE_FIELD_START && p->num_fields == 0 && p->unparsed_size == 0 &&
           !p->pending_lf_skip && p->bom_matched == 0 && p->scan_resume == 0 &&
           d != q && d != '\n' && d != '\r' && q != '\n' && q != '\r';
}

static size_t csv_par_cpu_count(void) {
#ifdef _WIN32
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    return si.dwNumberOfProcessors > 0 ? (size_t)si.dwNumberOfProcessors : 1;
#else
    long n = -1;
#  if defined(_SC_NPROCESSORS_ONLN)
    n = sysconf(_SC_NPROCESSORS_ONLN);
#  elif defined(__APPLE__)
    n = sysconf(58);  // _SC_NPROCESSORS_ONLN, hidden by _POSIX_C_SOURCE
#  endif
    return n > 0 ? (size_t)n : 1;
#endif
}

// Sequential parse of buf[from, sz) on the caller's parser.
static csv_error_t csv_par_sequential(csv_parser_t *p, const char *buf, size_t from, size_t sz) {
    p->in_parallel = true;
    const csv_error_t e = csv_parse_buffer(p, buf + from, sz - from, true);
    p->in_parallel = false;
    return e;
}

static void csv_par_ctx_free(csv_par_ctx_t *c) {
    if (c->slots)
        for (size_t i = 0; i < c->window; i++) csv_par_slot_free(&c->slots[i]);
    free(c->slots);
    free(c->seg_odd);
    free(c->scanned);
    free(c->start_odd);
    free(c->res);
    free(c);
}

static csv_error_t csv_parse_parallel(csv_parser_t *p, const char *buf, size_t sz) {
    // Decide the BOM here, as the sequential parse would.
    size_t start = 0;
    if (!p->bom_done) {
        p->bom_done = true;
        if (sz >= 3 && memcmp(buf, CSV_UTF8_BOM, 3) == 0) {
            start = 3;
            p->stats.total_bytes_processed += 3;
            p->current_row_start_offset = p->stats.total_bytes_processed;
        }
    }
    const uint64_t base = p->stats.total_bytes_processed - start;
    const size_t avail = sz - start;

    size_t nthreads = p->options.num_threads > 1 ? (size_t)p->options.num_threads : csv_par_cpu_count();
    if (nthreads > SONICSV_PARALLEL_MAX_THREADS) nthreads = SONICSV_PARALLEL_MAX_THREADS;
    // A few segments per thread keeps the workers balanced.
    size_t seg_bytes = avail / (nthreads * 4);
    if (seg_bytes < SONICSV_PARALLEL_CHUNK_MIN) seg_bytes = SONICSV_PARALLEL_CHUNK_MIN;
    if (seg_bytes > SONICSV_PARALLEL_CHUNK_MAX) seg_bytes = SONICSV_PARALLEL_CHUNK_MAX;
    if (seg_bytes == 0) seg_bytes = 1;
    const size_t nseg = avail / seg_bytes + (avail % seg_bytes != 0);
    if (nthreads > nseg) nthreads = nseg;
    if (nthreads < 2) return csv_par_sequential(p, buf, start, sz);

    csv_par_ctx_t *c = (csv_par_ctx_t *)calloc(1, sizeof(csv_par_ctx_t));
    if (!c) return csv_par_sequential(p, buf, start, sz);
    c->buf = buf;
    c->sz = sz;
    c->start = start;
    c->base = base;
    c->quote = p->options.quote_char;
    c->simd_features = p->simd_features;
    c->seg_bytes = seg_bytes;
    c->nseg = nseg;
    c->window = nthreads * SONICSV_PARALLEL_WINDOW;
    if (c->window > nseg) c->window = nseg;
    c->seg_odd = (uint8_t *)calloc(nseg, 1);
    c->scanned = (uint8_t *)calloc(nseg, 1);
    c->start_odd = (uint8_t *)calloc(nseg + 1, 1);
    c->slots = (csv_par_slot_t *)calloc(c->window, sizeof(csv_par_slot_t));
    c->unordered = p->options.parallel_unordered;
    c->cb = p->row_callback;
    c->ud = p->row_callback_data;
    c->rows_base = p->stats.total_rows_parsed;
    if (c->unordered) c->res = (csv_par_res_t *)calloc(nseg, sizeof(csv_par_res_t));
    csv_par_worker_t *workers = (csv_par_worker_t *)calloc(nthreads, sizeof(csv_par_worker_t));
    bool sync_ok = false;
    if (c->seg_odd && c->scanned && c->start_odd && c->slots && workers && (!c->unordered || c->res) &&
        csv_mutex_init(&c->mu) == 0) {
        if (csv_cond_init(&c->cv_work) == 0) {
            if (csv_cond_init(&c->cv_done) == 0) sync_ok = true;
            else csv_cond_destroy(&c->cv_work);
        }
        if (!sync_ok) csv_mutex_destroy(&c->mu);
    }
    if (!sync_ok) {
        free(workers);
        csv_par_ctx_free(c);
        return csv_par_sequential(p, buf, start, sz);
    }
    for (size_t i = 0; i < c->window; i++) c->slots[i].collect = p->row_callback != NULL;

    // Worker parsers: the caller's options, sequential, no error callback
    // (errors are reported by the caller's own parse, see above).
    csv_parse_options_t wopts = p->options;
    wopts.enable_parallel = false;
    wopts.num_threads = 1;
    size_t nworkers = 0;
    for (size_t i = 0; i < nthreads; i++) {
        csv_par_worker_t *wk = &workers[nworkers];
        wk->ctx = c;
        wk->index = (unsigned)nworkers;
        wk->slot.collect = p->row_callback != NULL;
        wk->parser = csv_parser_create(&wopts);
        if (!wk->parser) break;
        if (csv_thread_create(&wk->tid, c->unordered ? csv_par_thread_unordered : csv_par_thread, wk) != 0) {
            csv_parser_destroy(wk->parser);
            break;
        }
        nworkers++;
    }

    // Deliver in task order. `resume` is where a sequential parse has to take
    // over (the input end when every chunk was delivered).
    size_t resume = start;
    bool delivered_any = false;
    size_t nchunks = 0, ndelivered = 0;
    if (nworkers > 0 && c->unordered) {
        // The workers deliver; collect their totals once they are done.
        for (size_t i = 0; i < nworkers; i++) {
            csv_thread_join(workers[i].tid);
            csv_parser_destroy(workers[i].parser);
            csv_par_slot_free(&workers[i].slot);
            free(workers[i].fields);
        }
        for (size_t k = 0; k < c->chain; k++) {
            const csv_par_res_t *r = &c->res[k];
            if (r->empty) continue;
            p->stats.total_rows_parsed += r->rows;
            p->stats.total_fields_parsed += r->fields;
            p->sum_field_size += r->sum_field_size;
            p->sum_row_size += r->sum_row_size;
            p->stats.total_bytes_processed = base + r->hi;
            p->current_row_start_offset = r->hi == sz ? r->row_start_offset : base + r->hi;
            delivered_any = true;
            ndelivered++;
            resume = r->hi;
        }
        nchunks = ndelivered + (c->chain < c->nseg);
    } else     if (nworkers > 0) {
        const csv_row_callback_t cb = p->row_callback;
        void *const ud = p->row_callback_data;
        csv_field_t *fields = NULL;  // the delivered row's fields (reused, like the parser's)
        size_t fields_cap = 0;
        size_t k = 0;
        for (; k < c->nseg; k++) {
            csv_par_slot_t *s = &c->slots[k % c->window];
            csv_mutex_lock(&c->mu);
            while (!s->done) csv_cond_wait(&c->cv_done, &c->mu);
            csv_mutex_unlock(&c->mu);
            if (!s->empty) {
                nchunks++;
                if (!s->clean) break;
                if (cb && s->max_fields > fields_cap) {
                    csv_field_t *grown = (csv_field_t *)realloc(fields, s->max_fields * sizeof(csv_field_t));
                    if (!grown) break;
                    fields = grown;
                    fields_cap = s->max_fields;
                }
                if (cb) {
                    csv_par_deliver(s, cb, ud, fields, &p->stats.total_rows_parsed, 0);
                } else {
                    p->stats.total_rows_parsed += s->rows_parsed;
                }
                p->stats.total_fields_parsed += s->fields_parsed;
                p->sum_field_size += s->sum_field_size;
                p->sum_row_size += s->sum_row_size;
                p->stats.total_bytes_processed = base + s->hi;
                p->current_row_start_offset = s->hi == sz ? s->row_start_offset : base + s->hi;
                delivered_any = true;
                ndelivered++;
                resume = s->hi;
            }
            csv_mutex_lock(&c->mu);
            s->done = false;
            c->delivered = k + 1;
            csv_cond_broadcast(&c->cv_work);
            csv_mutex_unlock(&c->mu);
        }
        if (k < c->nseg) resume = c->slots[k % c->window].lo;
        csv_mutex_lock(&c->mu);
        c->stop = true;
        csv_cond_broadcast(&c->cv_work);
        csv_mutex_unlock(&c->mu);
        for (size_t i = 0; i < nworkers; i++) {
            csv_thread_join(workers[i].tid);
            csv_parser_destroy(workers[i].parser);
        }
        free(fields);
    }
    CSV_PAR_TEST_HOOK(if (nworkers > 0) {
        csv_par_test_stats.runs++;
        csv_par_test_stats.chunks += nchunks;
        csv_par_test_stats.chunks_delivered += ndelivered;
        csv_par_test_stats.fallbacks += resume < sz;
    });
    (void)nchunks;
    (void)ndelivered;
    csv_cond_destroy(&c->cv_done);
    csv_cond_destroy(&c->cv_work);
    csv_mutex_destroy(&c->mu);
    free(workers);
    csv_par_ctx_free(c);

    if (resume == sz) return CSV_OK;
    // Sequential from the first chunk that couldn't be used. Chunks before
    // it ended at row boundaries, where the sequential parse has exactly
    // this state.
    if (delivered_any) {
        p->stats.total_bytes_processed = base + resume;
        p->current_row_start_offset = base + resume;
    }
    return csv_par_sequential(p, buf, resume, sz);
}
#endif  // SONICSV_PARALLEL_SUPPORTED

#if !defined(_WIN32) && !defined(__wasi__) && !defined(__EMSCRIPTEN__) && !defined(SONICSV_NO_MMAP)
// Kept noinline so the 128 KB stack buffer is only allocated when parsing a
// small file (<= CSV_STACK_READ_MAX), never on mmap'd or large-file paths.
static sonicsv_noinline csv_error_t csv_parse_fd_stack(csv_parser_t *p, int fd, size_t file_size) {
    sonicsv_aligned(16) char stack_buf[CSV_STACK_READ_MAX];
    size_t total_read = 0;
    bool io_error = false;
    while (total_read < file_size) {
        ssize_t n = read(fd, stack_buf + total_read, file_size - total_read);
        if (n < 0) {
            if (errno == EINTR) continue;
            io_error = true;
            break;
        }
        if (n == 0) break;
        total_read += (size_t)n;
    }
    close(fd);
    if (io_error) return report_error(p, CSV_ERROR_IO_ERROR, "File read error");
    return csv_parse_buffer(p, stack_buf, total_read, true);
}
#endif

SONICSV_API csv_error_t csv_parse_file(csv_parser_t *p, const char *filename) {
    // Enhanced parameter validation
    if (!p) return CSV_ERROR_INVALID_ARGS;
    if (!filename || strlen(filename) == 0) return CSV_ERROR_INVALID_ARGS;
    if (strlen(filename) > 4096) return CSV_ERROR_INVALID_ARGS;

#if !defined(_WIN32) && !defined(__wasi__) && !defined(__EMSCRIPTEN__) && !defined(SONICSV_NO_MMAP)
    // POSIX: zero-copy via mmap (unless disabled).
    if (!p->options.disable_mmap) {
        int fd = open(filename, O_RDONLY);
        if (fd < 0) return report_error(p, CSV_ERROR_IO_ERROR, "Could not open file");

        struct stat st;
        if (fstat(fd, &st) < 0) {
            close(fd);
            return report_error(p, CSV_ERROR_IO_ERROR, "Could not stat file");
        }

        // Reject non-regular files (directories, devices, sockets, FIFOs):
        // mmap on these has undefined or surprising behavior.
        if (!S_ISREG(st.st_mode)) {
            close(fd);
            return report_error(p, CSV_ERROR_IO_ERROR, "Not a regular file");
        }

        // st_size is off_t which can exceed size_t on a 32-bit address space.
        // Refuse to map files larger than the address space; the user can
        // fall back to streaming via csv_parse_stream.
        if (st.st_size < 0 || (uintmax_t)st.st_size > (uintmax_t)SIZE_MAX) {
            close(fd);
            return report_error(p, CSV_ERROR_IO_ERROR,
                                "File too large for in-memory parse");
        }

        size_t file_size = (size_t)st.st_size;
        if (file_size == 0) {
            close(fd);
            return CSV_OK; // Empty file
        }

        // Small files: a plain read() beats mmap (avoids mmap/munmap and per-page
        // minor faults). Very small files (<= 128 KB) use an isolated stack
        // buffer helper to avoid heap allocation overhead completely.
        if (file_size <= CSV_STACK_READ_MAX) {
            return csv_parse_fd_stack(p, fd, file_size);
        }
        if (file_size <= CSV_MMAP_MIN_SIZE) {
            char *heap_buf = (char *)csv_aligned_alloc(file_size, SONICSV_SIMD_ALIGN);
            if (!heap_buf) {
                close(fd);
                return CSV_ERROR_OUT_OF_MEMORY;
            }
            size_t total_read = 0;
            bool io_error = false;
            while (total_read < file_size) {
                ssize_t n = read(fd, heap_buf + total_read, file_size - total_read);
                if (n < 0) {
                    if (errno == EINTR) continue;
                    io_error = true;
                    break;
                }
                if (n == 0) break; // short read (e.g. concurrent truncation)
                total_read += (size_t)n;
            }
            close(fd);
            if (io_error) {
                csv_aligned_free(heap_buf);
                return report_error(p, CSV_ERROR_IO_ERROR, "File read error");
            }
            csv_error_t result = csv_parse_buffer(p, heap_buf, total_read, true);
            csv_aligned_free(heap_buf);
            return result;
        }

        // Memory-map the file for zero-copy access
#ifdef __APPLE__
        void *mapped = mmap(NULL, file_size, PROT_READ, MAP_PRIVATE, fd, 0);
#else
        void *mapped = mmap(NULL, file_size, PROT_READ, MAP_PRIVATE | MAP_NORESERVE, fd, 0);
#endif
        close(fd);

        if (mapped == MAP_FAILED) {
            // Fallback to stream parsing
            FILE *f = fopen(filename, "rb");
            if (!f) return report_error(p, CSV_ERROR_IO_ERROR, "Could not open file");
            csv_error_t result = csv_parse_stream(p, f);
            fclose(f);
            return result;
        }

        // Advise the kernel about access pattern. POSIX_MADV_* / MADV_* are
        // *values*, not flags — bitwise OR'ing them is a silent semantic bug
        // (the OR coincidentally evaluates to WILLNEED). Issue two separate
        // calls instead. posix_madvise is the portable spelling; fall back
        // to madvise on systems where only it's available.
#if defined(__APPLE__) || defined(_POSIX_ADVISORY_INFO)
        posix_madvise(mapped, file_size, POSIX_MADV_SEQUENTIAL);
        posix_madvise(mapped, file_size, POSIX_MADV_WILLNEED);
#elif defined(MADV_SEQUENTIAL)
        madvise(mapped, file_size, MADV_SEQUENTIAL);
#  ifdef MADV_WILLNEED
        madvise(mapped, file_size, MADV_WILLNEED);
#  endif
#endif

        // Parse the entire file at once - zero copy
        csv_error_t result = csv_parse_buffer(p, (const char *)mapped, file_size, true);

        munmap(mapped, file_size);
        return result;
    }
#elif defined(_WIN32) && !defined(SONICSV_NO_MMAP)
    // Windows: zero-copy via MapViewOfFile when not disabled.
    if (!p->options.disable_mmap) {
        HANDLE hFile = CreateFileA(filename, GENERIC_READ, FILE_SHARE_READ, NULL,
                                   OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
        if (hFile != INVALID_HANDLE_VALUE) {
            LARGE_INTEGER size;
            if (!GetFileSizeEx(hFile, &size)) {
                CloseHandle(hFile);
                return report_error(p, CSV_ERROR_IO_ERROR, "Could not stat file");
            }
            if (size.QuadPart == 0) {
                CloseHandle(hFile);
                return CSV_OK;
            }
            // Refuse to map files that exceed size_t (matters on 32-bit Windows).
            if ((unsigned long long)size.QuadPart > (unsigned long long)SIZE_MAX) {
                CloseHandle(hFile);
                return report_error(p, CSV_ERROR_IO_ERROR,
                                    "File too large for in-memory parse");
            }
            HANDLE hMap = CreateFileMappingA(hFile, NULL, PAGE_READONLY, 0, 0, NULL);
            if (hMap) {
                void *mapped = MapViewOfFile(hMap, FILE_MAP_READ, 0, 0, 0);
                if (mapped) {
                    csv_error_t result = csv_parse_buffer(p, (const char*)mapped,
                                                          (size_t)size.QuadPart, true);
                    UnmapViewOfFile(mapped);
                    CloseHandle(hMap);
                    CloseHandle(hFile);
                    return result;
                }
                CloseHandle(hMap);
            }
            CloseHandle(hFile);
            // fall through to fopen-based stream parsing
        }
    }
#endif

    // Fallback: stream-based parsing
    FILE *f = fopen(filename, "rb");
    if (!f) return report_error(p, CSV_ERROR_IO_ERROR, "Could not open file");
    csv_error_t result = csv_parse_stream(p, f);
    fclose(f);
    return result;
}
 
 SONICSV_API csv_error_t csv_parse_stream(csv_parser_t *p, FILE *stream) {
   // Enhanced parameter validation
   if (!p) return CSV_ERROR_INVALID_ARGS;
   if (!stream) return CSV_ERROR_INVALID_ARGS;
   if (ferror(stream)) return CSV_ERROR_IO_ERROR; // Check stream state
 
   if (p->options.buffer_size == 0) return CSV_ERROR_INVALID_ARGS;

   char *buffer = (char *)csv_aligned_alloc(p->options.buffer_size, SONICSV_SIMD_ALIGN);
   if (!buffer) return CSV_ERROR_OUT_OF_MEMORY;

   csv_error_t err = CSV_OK;
   size_t bytes_read;
   while ((bytes_read = fread(buffer, 1, p->options.buffer_size, stream)) > 0) {
     if ((err = csv_parse_buffer(p, buffer, bytes_read, false)) != CSV_OK) break;
   }

   // A read error must not be reported as a clean end of input: flushing
   // would deliver a truncated last row as if it were complete.
   if (ferror(stream)) {
     err = report_error(p, CSV_ERROR_IO_ERROR, "File read error");
   } else if (err == CSV_OK) {
     err = csv_parse_buffer(p, "", 0, true);
   }
   csv_aligned_free(buffer);
   return err;
 }
 
 SONICSV_API csv_error_t csv_parse_string(csv_parser_t *p, const char *csv_line) {
     // Enhanced parameter validation
     if (!p) return CSV_ERROR_INVALID_ARGS;
     if (!csv_line) return CSV_ERROR_INVALID_ARGS;
     // max_row_size applies per row (enforced while parsing), not to the
     // whole string, which may hold many rows.
     return csv_parse_buffer(p, csv_line, strlen(csv_line), true);
 }
 
 SONICSV_API csv_stats_t csv_parser_get_stats(const csv_parser_t *p) {
   if (!p) {
     csv_stats_t zero;
     memset(&zero, 0, sizeof(zero));
     return zero;
   }
   csv_stats_t stats = p->stats;
   struct timespec current_time;
   csv_clock_now(&current_time);
   uint64_t elapsed_ns = (current_time.tv_sec - p->start_time.tv_sec) * 1000000000ULL +
                         (current_time.tv_nsec - p->start_time.tv_nsec);
   stats.parse_time_ns = elapsed_ns;
   if (elapsed_ns > 0) stats.throughput_mbps = (stats.total_bytes_processed / (1024.0 * 1024.0)) / (elapsed_ns / 1e9);
   // Explicit casts to uint32_t: stats fields are uint32_t but the MSVC
   // stdatomic shim returns `unsigned long long` and the memory arithmetic
   // is size_t. The values always fit, but /W3 flags the implicit narrowing.
   stats.simd_acceleration_used = (uint32_t)atomic_load_explicit(&g_simd_features_atomic, memory_order_acquire);
   stats.peak_memory_kb = (uint32_t)(csv_parser_buffer_bytes(p) / 1024);

   // Derive averages from incremental sums (kept out of the per-field hot path).
   if (stats.total_fields_parsed > 0)
     stats.perf.avg_field_size = (double)p->sum_field_size / (double)stats.total_fields_parsed;
   if (stats.total_rows_parsed > 0)
     stats.perf.avg_row_size = (double)p->sum_row_size / (double)stats.total_rows_parsed;

   if (stats.peak_memory_kb > 0) {
     stats.perf.memory_efficiency = (double)stats.total_bytes_processed / (stats.peak_memory_kb * 1024);
   }

   return stats;
 }
 
 SONICSV_API void csv_print_stats(const csv_parser_t *p) {
   if (!p) return;
   csv_stats_t s = csv_parser_get_stats(p);
   printf("--- SonicSV Parser Statistics ---\n"
          "  Bytes Processed: %llu\n  Rows Parsed:     %llu\n  Fields Parsed:   %llu\n"
          "  Parse Time:      %.3f ms\n  Throughput:      %.2f MB/s\n"
          "  Peak Memory:     %u KB\n  Errors:          %u\n"
          "  SIMD Operations: %llu\n  Scalar Fallbacks: %llu\n"
          "  SIMD Features:   ",
          (unsigned long long)s.total_bytes_processed, (unsigned long long)s.total_rows_parsed,
          (unsigned long long)s.total_fields_parsed, s.parse_time_ns / 1e6, s.throughput_mbps,
          s.peak_memory_kb, s.errors_encountered,
          (unsigned long long)s.perf.simd_ops, (unsigned long long)s.perf.scalar_fallbacks);
   if (s.simd_acceleration_used == CSV_SIMD_NONE) printf("None");
   else {
     if (s.simd_acceleration_used & CSV_SIMD_AVX512) printf("AVX-512 ");
     if (s.simd_acceleration_used & CSV_SIMD_AVX2) printf("AVX2 ");
     if (s.simd_acceleration_used & CSV_SIMD_AVX) printf("AVX ");
     if (s.simd_acceleration_used & CSV_SIMD_SSE4_2) printf("SSE4.2 ");
     if (s.simd_acceleration_used & CSV_SIMD_PCLMUL) printf("PCLMUL ");
     if (s.simd_acceleration_used & CSV_SIMD_NEON) printf("NEON ");
     if (s.simd_acceleration_used & CSV_SIMD_SVE) printf("SVE ");
   }
   printf("\n---------------------------------\n");
 }
 
SONICSV_API uint32_t csv_get_simd_features(void) {
    uint32_t v = (uint32_t)atomic_load_explicit(&g_simd_features_atomic, memory_order_relaxed);
    if (sonicsv_likely(v != 0))
        return v & ~CSV_SIMD_INITIALIZED_FLAG;
    return csv_simd_init() & ~CSV_SIMD_INITIALIZED_FLAG;
}
 
 SONICSV_API const csv_field_t *csv_get_field(const csv_row_t *row, size_t index) {
     if (!row || !row->fields || index >= row->num_fields) return NULL;
     return &row->fields[index];
 }
 
 SONICSV_API size_t csv_get_num_fields(const csv_row_t *row) {
     if (!row) return 0;
     return row->num_fields;
 }
 
 // --- String Pool Implementation ---
 // Buckets store byte offsets into pool->data (not raw pointers). pool->data
 // is grown via ensure_capacity, which reallocates and frees the old buffer;
 // any cached `const char*` would dangle after that. Offsets stay valid
 // across resize. `used` distinguishes an empty slot from a real entry at
 // offset 0, since memset-zeroed buckets would otherwise look like valid
 // entries pointing at the start of pool->data.
 typedef struct {
   const char *str;
   size_t length;
   uint32_t hash;
   uint32_t used;
 } csv_pool_entry_t;

 // Interned strings live in a chain of blocks that are never reallocated, so
 // a pointer returned by csv_string_pool_intern stays valid until the pool is
 // cleared or destroyed, however many strings are added afterwards.
 typedef struct csv_pool_block {
   struct csv_pool_block *next;
   size_t capacity;
   size_t used;
   char *data;  // points just past this header
 } csv_pool_block_t;

 struct sonicsv_aligned(64) csv_string_pool {
   csv_pool_entry_t* buckets;
   uint32_t num_buckets;
   uint32_t num_items;
   csv_pool_block_t *blocks;   // most recent block first
   size_t block_size;          // capacity of the next block to allocate
 };

 #define CSV_STRING_POOL_MAX_BLOCK (1024 * 1024)

 static sonicsv_always_inline uint32_t fnv1a_hash(const char* str, size_t len) {
   uint32_t hash = 0x811c9dc5;
   for (size_t i = 0; i < len; i++) {
     hash ^= (unsigned char)str[i];
     hash *= 0x01000193;
   }
   return hash;
 }

 static sonicsv_always_inline uint32_t next_power_of_2(uint32_t n) {
   if (n <= 1) return 2;
   n--;
   n |= n >> 1;
   n |= n >> 2;
   n |= n >> 4;
   n |= n >> 8;
   n |= n >> 16;
   return n + 1;
 }

 static csv_error_t pool_resize(csv_string_pool_t* pool) {
   uint32_t old_num_buckets = pool->num_buckets;
   csv_pool_entry_t* old_buckets = pool->buckets;
   if (old_num_buckets > UINT32_MAX / 2) return CSV_ERROR_OUT_OF_MEMORY;
   uint32_t new_num_buckets = next_power_of_2(old_num_buckets * 2);

   csv_pool_entry_t* new_buckets = (csv_pool_entry_t*)csv_aligned_alloc(new_num_buckets * sizeof(csv_pool_entry_t), SONICSV_SIMD_ALIGN);
   if (!new_buckets) return CSV_ERROR_OUT_OF_MEMORY;
   memset(new_buckets, 0, new_num_buckets * sizeof(csv_pool_entry_t));

   for (uint32_t i = 0; i < old_num_buckets; i++) {
     if (old_buckets[i].used) {
       uint32_t index = old_buckets[i].hash & (new_num_buckets - 1);
       while (new_buckets[index].used) {
         index = (index + 1) & (new_num_buckets - 1);
       }
       new_buckets[index] = old_buckets[i];
     }
   }

   csv_aligned_free(old_buckets);
   pool->buckets = new_buckets;
   pool->num_buckets = new_num_buckets;
   return CSV_OK;
 }

 // Reserve `n` bytes of string storage, starting a new block when the current
 // one is full. Existing blocks never move.
 static char *pool_reserve(csv_string_pool_t *pool, size_t n) {
   csv_pool_block_t *b = pool->blocks;
   if (b && b->capacity - b->used >= n) {
     char *dst = b->data + b->used;
     b->used += n;
     return dst;
   }
   size_t cap = pool->block_size > n ? pool->block_size : n;
   if (cap > SIZE_MAX - sizeof(csv_pool_block_t)) return NULL;
   b = (csv_pool_block_t *)csv_aligned_alloc(sizeof(csv_pool_block_t) + cap, SONICSV_SIMD_ALIGN);
   if (!b) return NULL;
   b->data = (char *)(b + 1);
   b->next = pool->blocks;
   b->capacity = cap;
   b->used = n;
   pool->blocks = b;
   if (pool->block_size < CSV_STRING_POOL_MAX_BLOCK) pool->block_size *= 2;
   return b->data;
 }

 SONICSV_API csv_string_pool_t *csv_string_pool_create(size_t initial_capacity) {
   csv_string_pool_t *pool = (csv_string_pool_t *)csv_aligned_alloc(sizeof(csv_string_pool_t), 64);
   if (!pool) return NULL;

   memset(pool, 0, sizeof(csv_string_pool_t));
   pool->block_size = initial_capacity > 0 ? initial_capacity : 4096;
   pool->num_buckets = 16;
   pool->buckets = (csv_pool_entry_t *)csv_aligned_alloc(pool->num_buckets * sizeof(csv_pool_entry_t), SONICSV_SIMD_ALIGN);
   if (!pool->buckets) {
     csv_string_pool_destroy(pool);
     return NULL;
   }
   memset(pool->buckets, 0, pool->num_buckets * sizeof(csv_pool_entry_t));
   return pool;
 }

 SONICSV_API void csv_string_pool_destroy(csv_string_pool_t *pool) {
   if (!pool) return;
   csv_pool_block_t *b = pool->blocks;
   while (b) {
     csv_pool_block_t *next = b->next;
     csv_aligned_free(b);
     b = next;
   }
   csv_aligned_free(pool->buckets);
   csv_aligned_free(pool);
 }

 SONICSV_API void csv_string_pool_clear(csv_string_pool_t *pool) {
   if (!pool) return;
   memset(pool->buckets, 0, pool->num_buckets * sizeof(csv_pool_entry_t));
   pool->num_items = 0;
   // Keep the newest (largest) block for reuse, release the rest.
   csv_pool_block_t *b = pool->blocks;
   if (b) {
     csv_pool_block_t *rest = b->next;
     while (rest) {
       csv_pool_block_t *next = rest->next;
       csv_aligned_free(rest);
       rest = next;
     }
     b->next = NULL;
     b->used = 0;
   }
 }

 SONICSV_API const char *csv_string_pool_intern(csv_string_pool_t *pool, const char *str, size_t length) {
   if (!pool || !str) return NULL;
   if (length == SIZE_MAX) return NULL;

   if (pool->num_items * 4 >= pool->num_buckets * 3) {
     if (pool_resize(pool) != CSV_OK) return NULL;
   }

   uint32_t hash = fnv1a_hash(str, length);
   uint32_t index = hash & (pool->num_buckets - 1);

   while (pool->buckets[index].used) {
     if (pool->buckets[index].hash == hash &&
         pool->buckets[index].length == length &&
         memcmp(pool->buckets[index].str, str, length) == 0) {
       return pool->buckets[index].str;
     }
     index = (index + 1) & (pool->num_buckets - 1);
   }

   char *new_str = pool_reserve(pool, length + 1);
   if (!new_str) return NULL;
   memcpy(new_str, str, length);
   new_str[length] = '\0';

   pool->buckets[index].str = new_str;
   pool->buckets[index].length = length;
   pool->buckets[index].hash = hash;
   pool->buckets[index].used = 1;
   pool->num_items++;
   return new_str;
 }

 #endif // SONICSV_IMPLEMENTATION
 
 #endif // SONICSV_H
 
