/*
 * SonicSV differential fuzzer.
 *
 * Compares SonicSV against a tiny byte-at-a-time reference parser that models
 * the library's intended semantics (RFC 4180 plus SonicSV's documented
 * leniencies), across several entry points and option combinations.
 *
 * Build and run with the default settings: `make fuzz` (FUZZ_ARGS="..." to
 * override). To build against any copy of sonicsv.h, select it with -I:
 *   clang -std=c11 -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer \
 *         -D_POSIX_C_SOURCE=200809L -D_DEFAULT_SOURCE -I<dir-with-sonicsv.h> \
 *         -o fuzz_asan tests/fuzz_differential.c
 *   clang -std=c11 -O3 -march=native -D_POSIX_C_SOURCE=200809L -D_DEFAULT_SOURCE \
 *         -I<dir> -o fuzz_o3 tests/fuzz_differential.c
 *   x86_64 under Rosetta: add `-arch x86_64 -msse4.2` (or `-mavx2`).
 *
 * Run:
 *   ./fuzz --seed 1 --iters 100000              fuzz; print minimized failures
 *   ./fuzz --seed 1 --start 4711 --iters 1 -v    replay one iteration
 *   ./fuzz --input 'a,b,' [--delim ';'] [--no-ignore-empty] [--no-double-quote]
 *          [--trim] [--strict] [--bufsize N] [--cuts 3,10]
 *                                               run one C-escaped input through
 *                                               every entry point
 *   ./fuzz --audit                               targeted resource/semantic checks
 *
 * Other flags:
 *   --features auto|native|0xMASK   SIMD feature mask forced into the library
 *                                   (auto = randomize among subsets of native)
 *   --no-offsets                    don't compare row byte_offset / row_number
 *   --no-bom                        never generate a UTF-8 BOM prefix
 *   --modes LIST                    comma list of whole,chunk,chunkfinal,file,stream,
 *                                   par,parfile,paru,parufile
 *   --threads N                     worker threads for the par modes (default: random 2..8)
 *   --par-chunk N                   parallel chunk size in bytes (default: random)
 *   --max-field N / --max-row N     max_field_size / max_row_size (par modes pick these
 *                                   at random for some cases; checked against sequential)
 *
 * The par/parfile modes run csv_parse_buffer / csv_parse_file with
 * enable_parallel and a parallel threshold of 1 byte, so even tiny inputs are
 * split into many chunks. Besides the reference comparison, they must match
 * the sequential parse exactly: rows, row numbers, offsets, return code,
 * error callbacks (code, message, row number) and stats totals.
 *   --max-fail N                    stop after N distinct minimized failures
 *   --ignore-known                  end every generated input with '\n' (skips
 *                                   the end-of-input flush cases when triaging)
 */
#ifndef SONICSV_IMPLEMENTATION
#define SONICSV_IMPLEMENTATION
#endif
#include <stddef.h>
/* Parallel tuning knobs as variables so each case picks its own chunk size. */
static size_t g_par_chunk = 16;
#define SONICSV_PARALLEL_MIN_BYTES 1
#define SONICSV_PARALLEL_TEST_HOOKS
#define SONICSV_PARALLEL_CHUNK_MIN g_par_chunk
#define SONICSV_PARALLEL_CHUNK_MAX g_par_chunk
#include "sonicsv.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdarg.h>
#include <unistd.h>
#include <time.h>

/* ------------------------------------------------------------------------ */
/* RNG (splitmix64)                                                          */
/* ------------------------------------------------------------------------ */
typedef struct { uint64_t s; } rng_t;
static uint64_t rng_next(rng_t *r) {
    uint64_t z = (r->s += 0x9E3779B97F4A7C15ull);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}
static size_t rng_below(rng_t *r, size_t n) { return n ? (size_t)(rng_next(r) % n) : 0; }
static bool rng_chance(rng_t *r, unsigned pct) { return rng_below(r, 100) < pct; }

/* ------------------------------------------------------------------------ */
/* Byte buffer                                                               */
/* ------------------------------------------------------------------------ */
typedef struct { unsigned char *d; size_t n, cap; } bbuf_t;
static void bb_push(bbuf_t *b, unsigned char c) {
    if (b->n == b->cap) { b->cap = b->cap ? b->cap * 2 : 64; b->d = realloc(b->d, b->cap); }
    b->d[b->n++] = c;
}
static void bb_append(bbuf_t *b, const void *s, size_t n) {
    for (size_t i = 0; i < n; i++) bb_push(b, ((const unsigned char *)s)[i]);
}

/* ------------------------------------------------------------------------ */
/* Results                                                                   */
/* ------------------------------------------------------------------------ */
typedef struct { unsigned char *d; size_t n; bool quoted; } fld_t;
typedef struct { fld_t *f; size_t nf; uint64_t rownum; size_t off; } row_t;
typedef struct {
    row_t *r; size_t n, cap;
    int ret;          /* csv_error_t returned (0 = OK) */
    int cb_errors;    /* error callback invocations */
    int err_code;     /* last error callback: code, message, row number */
    const char *err_msg;
    uint64_t err_row;
    csv_stats_t st;   /* parser stats after the parse */
    bool oom_abort;   /* harness bailed (too many rows) */
} result_t;

static void res_free(result_t *res) {
    for (size_t i = 0; i < res->n; i++) {
        for (size_t j = 0; j < res->r[i].nf; j++) free(res->r[i].f[j].d);
        free(res->r[i].f);
    }
    free(res->r);
    memset(res, 0, sizeof(*res));
}
static row_t *res_add_row(result_t *res) {
    if (res->n == res->cap) {
        res->cap = res->cap ? res->cap * 2 : 16;
        res->r = realloc(res->r, res->cap * sizeof(row_t));
    }
    row_t *row = &res->r[res->n++];
    memset(row, 0, sizeof(*row));
    return row;
}

/* ------------------------------------------------------------------------ */
/* Options                                                                   */
/* ------------------------------------------------------------------------ */
typedef struct {
    char delim;
    bool dq, trim, ign, strict;
    size_t bufsize;   /* buffer_size for csv_parse_stream (disable_mmap) */
    size_t max_field, max_row;  /* 0 = default; set only by the par modes (not modeled by
                                   the reference, so those cases compare against sequential) */
} topts_t;

/* --ignore-known: shape generated inputs so already-reported bug classes stop
 * firing (currently: every input ends with '\n', which hides the EOF-flush
 * bugs for trailing delimiters and pending quoted fields). */
static bool g_known = false;
static bool g_no_bom = false;   /* --no-bom: never generate a UTF-8 BOM */

/* ------------------------------------------------------------------------ */
/* Reference parser                                                          */
/* ------------------------------------------------------------------------ */
enum { R_START, R_UNQ, R_INQ, R_QAFTER };

typedef struct {
    const topts_t *o;
    result_t *res;
    fld_t *cur; size_t ncur, capcur;
    bbuf_t fb;
    size_t row_off;
} refctx_t;

static void ref_emit_field(refctx_t *c, bool quoted) {
    const unsigned char *s = c->fb.d; size_t n = c->fb.n;
    if (!quoted && c->o->trim) {
        while (n && (s[0] == ' ' || s[0] == '\t')) { s++; n--; }
        while (n && (s[n - 1] == ' ' || s[n - 1] == '\t')) n--;
    }
    if (c->ncur == c->capcur) {
        c->capcur = c->capcur ? c->capcur * 2 : 8;
        c->cur = realloc(c->cur, c->capcur * sizeof(fld_t));
    }
    fld_t *f = &c->cur[c->ncur++];
    f->d = malloc(n ? n : 1); if (n) memcpy(f->d, s, n);
    f->n = n; f->quoted = quoted;
    c->fb.n = 0;
}
static void ref_end_row(refctx_t *c, size_t next_off) {
    bool blank = c->ncur == 0 ||
                 (c->ncur == 1 && c->cur[0].n == 0 && !c->cur[0].quoted);
    if (c->ncur == 0 || (c->o->ign && blank)) {
        for (size_t i = 0; i < c->ncur; i++) free(c->cur[i].d);
    } else {
        row_t *row = res_add_row(c->res);
        row->f = c->cur; row->nf = c->ncur;
        row->rownum = c->res->n; row->off = c->row_off;
        c->cur = NULL; c->capcur = 0;
    }
    c->ncur = 0;
    c->row_off = next_off;
}

static void ref_parse(const unsigned char *in, size_t len, const topts_t *o, result_t *res) {
    memset(res, 0, sizeof(*res));
    refctx_t c; memset(&c, 0, sizeof(c));
    c.o = o; c.res = res;
    size_t i = 0;
    if (len >= 3 && in[0] == 0xEF && in[1] == 0xBB && in[2] == 0xBF) i = 3;
    c.row_off = i;
    const unsigned char D = (unsigned char)o->delim, Q = '"';
    int st = R_START;
    for (; i < len; i++) {
        unsigned char ch = in[i];
        bool nl = (ch == '\n' || ch == '\r');
        size_t after = i + 1;
        if (ch == '\r' && i + 1 < len && in[i + 1] == '\n') after = i + 2;
        switch (st) {
        case R_START:
            if (ch == Q) { st = R_INQ; c.fb.n = 0; }
            else if (ch == D) ref_emit_field(&c, false);
            else if (nl) { ref_emit_field(&c, false); ref_end_row(&c, after); i = after - 1; }
            else { bb_push(&c.fb, ch); st = R_UNQ; }
            break;
        case R_UNQ:
            if (ch == D) { ref_emit_field(&c, false); st = R_START; }
            else if (nl) { ref_emit_field(&c, false); ref_end_row(&c, after); i = after - 1; st = R_START; }
            else if (ch == Q && o->strict) { res->ret = CSV_ERROR_PARSE_ERROR; goto done; }
            else bb_push(&c.fb, ch);
            break;
        case R_INQ:
            if (ch == Q) st = R_QAFTER;
            else bb_push(&c.fb, ch);
            break;
        case R_QAFTER:
            if (ch == D) { ref_emit_field(&c, true); st = R_START; }
            else if (nl) { ref_emit_field(&c, true); ref_end_row(&c, after); i = after - 1; st = R_START; }
            else if (ch == ' ' || ch == '\t') { /* skipped */ }
            else if (ch == Q && o->dq) { bb_push(&c.fb, Q); st = R_INQ; }
            else if (o->strict) { res->ret = CSV_ERROR_PARSE_ERROR; goto done; }
            else { bb_push(&c.fb, Q); bb_push(&c.fb, ch); st = R_INQ; }
            break;
        }
    }
    /* EOF */
    switch (st) {
    case R_START:
        /* RFC 4180: a trailing delimiter introduces one more (empty) field. */
        if (c.ncur > 0) ref_emit_field(&c, false);
        break;
    case R_UNQ: ref_emit_field(&c, false); break;
    case R_INQ:
        if (o->strict) { res->ret = CSV_ERROR_PARSE_ERROR; goto done; }
        ref_emit_field(&c, true);
        break;
    case R_QAFTER:
        ref_emit_field(&c, true);
        break;
    }
    ref_end_row(&c, len);
done:
    for (size_t k = 0; k < c.ncur; k++) free(c.cur[k].d);
    free(c.cur); free(c.fb.d);
}

/* ------------------------------------------------------------------------ */
/* SonicSV runners                                                           */
/* ------------------------------------------------------------------------ */
enum { M_WHOLE, M_CHUNK, M_CHUNK_FINAL, M_FILE, M_STREAM, M_PAR, M_PARFILE, M_PARU, M_PARUFILE, M_COUNT };
static const char *mode_name[M_COUNT] = { "whole", "chunk", "chunkfinal", "file", "stream",
                                          "par", "parfile", "paru", "parufile" };
/* paru / parufile: parallel_unordered, where the row callback runs on the worker
 * threads. The rows are put back in row_number order before the comparison. */
static bool is_unordered_mode(int m) { return m == M_PARU || m == M_PARUFILE; }
static bool is_par_mode(int m) { return m == M_PAR || m == M_PARFILE || is_unordered_mode(m); }

#define MAX_ROWS_GUARD 2000000

static pthread_mutex_t g_row_mu = PTHREAD_MUTEX_INITIALIZER;

static void row_cb_locked(const csv_row_t *row, void *ud);

/* Row callback of the unordered modes: several workers call it at once. */
static void row_cb_mt(const csv_row_t *row, void *ud) {
    if (row->worker >= SONICSV_PARALLEL_MAX_THREADS) { fprintf(stderr, "row->worker out of range\n"); abort(); }
    pthread_mutex_lock(&g_row_mu);
    row_cb_locked(row, ud);
    pthread_mutex_unlock(&g_row_mu);
}

static int row_by_number(const void *a, const void *b) {
    const uint64_t x = ((const row_t *)a)->rownum, y = ((const row_t *)b)->rownum;
    return (x > y) - (x < y);
}

static void row_cb(const csv_row_t *row, void *ud) {
    if (row->worker != 0) { fprintf(stderr, "row->worker != 0 outside parallel_unordered\n"); abort(); }
    row_cb_locked(row, ud);
}

static void row_cb_locked(const csv_row_t *row, void *ud) {
    result_t *res = ud;
    if (res->n >= MAX_ROWS_GUARD) { res->oom_abort = true; return; }
    row_t *r = res_add_row(res);
    r->nf = row->num_fields;
    r->f = calloc(row->num_fields ? row->num_fields : 1, sizeof(fld_t));
    for (size_t i = 0; i < row->num_fields; i++) {
        const csv_field_t *f = &row->fields[i];
        r->f[i].n = f->size;
        r->f[i].quoted = f->quoted;
        r->f[i].d = malloc(f->size ? f->size : 1);
        if (f->size) memcpy(r->f[i].d, f->data, f->size);  /* must copy inside callback */
    }
    r->rownum = row->row_number;
    r->off = row->byte_offset;
}
static void err_cb(csv_error_t e, const char *m, uint64_t rn, void *ud) {
    result_t *res = ud;
    res->cb_errors++;
    res->err_code = (int)e;
    res->err_msg = m;
    res->err_row = rn;
}

static uint32_t g_native_features;
static char g_tmpfile[512];

static void set_features(uint32_t mask) {
    atomic_store_explicit(&g_simd_features_atomic, mask | CSV_SIMD_INITIALIZED_FLAG, memory_order_relaxed);
}

static csv_parser_t *mk_parser(const topts_t *o, bool disable_mmap, int par_threads, bool unordered,
                               result_t *res) {
    csv_parse_options_t po = csv_default_options();
    if (par_threads) { po.enable_parallel = true; po.num_threads = par_threads; po.parallel_unordered = unordered; }
    po.delimiter = o->delim;
    po.double_quote = o->dq;
    po.trim_whitespace = o->trim;
    po.ignore_empty_lines = o->ign;
    po.strict_mode = o->strict;
    if (o->max_field) po.max_field_size = o->max_field;
    if (o->max_row) po.max_row_size = o->max_row;
    po.disable_mmap = disable_mmap;
    if (disable_mmap && o->bufsize) po.buffer_size = o->bufsize;
    csv_parser_t *p = csv_parser_create(&po);
    if (!p) { fprintf(stderr, "csv_parser_create failed\n"); exit(2); }
    csv_parser_set_row_callback(p, unordered ? row_cb_mt : row_cb, res);
    csv_parser_set_error_callback(p, err_cb, res);
    return p;
}

/* Parse via one entry point. `cuts` are the chunk boundary positions (sorted,
 * strictly inside (0,len)). Each chunk is copied into an exact-size heap
 * allocation that is freed right after the call so ASan flags any retained
 * pointer into a caller buffer. */
static void run_sonic(int mode, const unsigned char *in, size_t len, const topts_t *o,
                      const size_t *cuts, size_t ncuts, uint32_t features, int threads,
                      result_t *res) {
    memset(res, 0, sizeof(*res));
    set_features(features);
    csv_parser_t *p = mk_parser(o, mode == M_STREAM, is_par_mode(mode) ? threads : 0,
                                is_unordered_mode(mode), res);
    csv_error_t e = CSV_OK;
    switch (mode) {
    case M_WHOLE:
    case M_PAR:
    case M_PARU: {
        char *b = malloc(len ? len : 1);
        if (len) memcpy(b, in, len);
        e = csv_parse_buffer(p, b, len, true);
        free(b);
        break;
    }
    case M_CHUNK:
    case M_CHUNK_FINAL: {
        size_t prev = 0;
        for (size_t k = 0; k <= ncuts && e == CSV_OK; k++) {
            size_t endp = k < ncuts ? cuts[k] : len;
            size_t n = endp - prev;
            bool last = (k == ncuts);
            bool fin = last && mode == M_CHUNK_FINAL;
            char *b = malloc(n ? n : 1);
            if (n) memcpy(b, in + prev, n);
            e = csv_parse_buffer(p, n ? b : "", n, fin);
            free(b);
            prev = endp;
        }
        if (e == CSV_OK && mode == M_CHUNK) e = csv_parse_buffer(p, "", 0, true);
        break;
    }
    case M_FILE:
    case M_PARFILE:
    case M_PARUFILE:
    case M_STREAM: {
        FILE *f = fopen(g_tmpfile, "wb");
        if (!f || (len && fwrite(in, 1, len, f) != len)) { perror("tmpfile"); exit(2); }
        fclose(f);
        e = csv_parse_file(p, g_tmpfile);
        break;
    }
    }
    res->ret = e;
    res->st = csv_parser_get_stats(p);
    csv_parser_destroy(p);
    if (is_unordered_mode(mode) && res->n > 1) qsort(res->r, res->n, sizeof(row_t), row_by_number);
}

/* ------------------------------------------------------------------------ */
/* Comparison                                                                */
/* ------------------------------------------------------------------------ */
enum { K_OK = 0, K_RET, K_ROWCOUNT, K_NFIELDS, K_DATA, K_QUOTED, K_ROWNUM, K_OFFSET, K_GUARD,
       K_SEQ_ROWS, K_SEQ_ERROR, K_SEQ_STATS };
static const char *kind_name[] = { "ok", "return-code", "row-count", "field-count",
                                   "field-data", "quoted-flag", "row_number", "byte_offset",
                                   "row-guard", "par-vs-seq-rows", "par-vs-seq-error",
                                   "par-vs-seq-stats" };
static bool g_check_offsets = true;

static int compare(const result_t *ref, const result_t *act, const topts_t *o, size_t *at_row) {
    *at_row = 0;
    if (act->oom_abort) return K_GUARD;
    if (o->strict) {
        bool re = ref->ret != 0, ae = act->ret != 0;
        if (re != ae) return K_RET;
        if (re && act->ret != CSV_ERROR_PARSE_ERROR) return K_RET;
    } else if (act->ret != 0) {
        return K_RET;
    }
    size_t n = ref->n < act->n ? ref->n : act->n;
    for (size_t i = 0; i < n; i++) {
        const row_t *a = &ref->r[i], *b = &act->r[i];
        *at_row = i;
        if (a->nf != b->nf) return K_NFIELDS;
        for (size_t j = 0; j < a->nf; j++) {
            if (a->f[j].n != b->f[j].n || memcmp(a->f[j].d, b->f[j].d, a->f[j].n) != 0) return K_DATA;
            if (a->f[j].quoted != b->f[j].quoted) return K_QUOTED;
        }
    }
    *at_row = n;
    if (ref->n != act->n) return K_ROWCOUNT;
    if (g_check_offsets) {
        for (size_t i = 0; i < n; i++) {
            *at_row = i;
            if (act->r[i].rownum != i + 1) return K_ROWNUM;
            if (ref->r[i].off != act->r[i].off) return K_OFFSET;
        }
    }
    return K_OK;
}

/* Parallel result vs the sequential csv_parse_buffer result: everything the
 * caller can observe must be identical. */
static int compare_seq(const result_t *seq, const result_t *par) {
    if (seq->n != par->n) return K_SEQ_ROWS;
    for (size_t i = 0; i < seq->n; i++) {
        const row_t *a = &seq->r[i], *b = &par->r[i];
        if (a->nf != b->nf || a->rownum != b->rownum || a->off != b->off) return K_SEQ_ROWS;
        for (size_t j = 0; j < a->nf; j++)
            if (a->f[j].n != b->f[j].n || a->f[j].quoted != b->f[j].quoted ||
                memcmp(a->f[j].d, b->f[j].d, a->f[j].n) != 0) return K_SEQ_ROWS;
    }
    if (seq->ret != par->ret || seq->cb_errors != par->cb_errors || seq->err_code != par->err_code ||
        seq->err_row != par->err_row ||
        (seq->err_msg != par->err_msg && (!seq->err_msg || !par->err_msg || strcmp(seq->err_msg, par->err_msg))))
        return K_SEQ_ERROR;
    const csv_stats_t *x = &seq->st, *y = &par->st;
    if (x->total_bytes_processed != y->total_bytes_processed || x->total_rows_parsed != y->total_rows_parsed ||
        x->total_fields_parsed != y->total_fields_parsed || x->errors_encountered != y->errors_encountered ||
        x->perf.avg_field_size != y->perf.avg_field_size || x->perf.avg_row_size != y->perf.avg_row_size)
        return K_SEQ_STATS;
    return K_OK;
}

/* ------------------------------------------------------------------------ */
/* Printing                                                                  */
/* ------------------------------------------------------------------------ */
static void print_escaped(FILE *out, const unsigned char *s, size_t n) {
    fputc('"', out);
    bool prev_hex = false;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = s[i];
        bool is_hexdigit = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
        if (prev_hex && is_hexdigit) fputs("\"\"", out);
        prev_hex = false;
        switch (c) {
        case '\n': fputs("\\n", out); break;
        case '\r': fputs("\\r", out); break;
        case '\t': fputs("\\t", out); break;
        case '"':  fputs("\\\"", out); break;
        case '\\': fputs("\\\\", out); break;
        default:
            if (c < 0x20 || c >= 0x7f) { fprintf(out, "\\x%02X", c); prev_hex = true; }
            else fputc(c, out);
        }
    }
    fputc('"', out);
}

static void print_rows(FILE *out, const char *label, const result_t *r, bool offsets) {
    fprintf(out, "  %s: ret=%d (%s) rows=%zu%s\n", label, r->ret,
            csv_error_string((csv_error_t)r->ret), r->n, r->oom_abort ? " [row guard hit]" : "");
    size_t lim = r->n > 12 ? 12 : r->n;
    for (size_t i = 0; i < lim; i++) {
        fprintf(out, "    [%zu]", i);
        if (offsets) fprintf(out, " (#%llu @%zu)", (unsigned long long)r->r[i].rownum, r->r[i].off);
        for (size_t j = 0; j < r->r[i].nf; j++) {
            fputc(' ', out);
            print_escaped(out, r->r[i].f[j].d, r->r[i].f[j].n);
            if (r->r[i].f[j].quoted) fputc('q', out);
        }
        fputc('\n', out);
    }
    if (r->n > lim) fprintf(out, "    ... %zu more rows\n", r->n - lim);
}

static void print_opts(FILE *out, const topts_t *o, uint32_t feat) {
    fprintf(out, "delim='%c' double_quote=%d trim=%d ignore_empty=%d strict=%d bufsize=%zu features=0x%X",
            o->delim, o->dq, o->trim, o->ign, o->strict, o->bufsize, feat);
    if (o->max_field || o->max_row)
        fprintf(out, " max_field_size=%zu max_row_size=%zu", o->max_field, o->max_row);
}
static void print_stats(FILE *out, const char *label, const result_t *r) {
    fprintf(out, "  %s stats: bytes=%llu rows=%llu fields=%llu errors=%u avg_field=%.17g avg_row=%.17g; "
            "err_cb=%d last=(%d, \"%s\", row %llu)\n", label,
            (unsigned long long)r->st.total_bytes_processed, (unsigned long long)r->st.total_rows_parsed,
            (unsigned long long)r->st.total_fields_parsed, r->st.errors_encountered,
            r->st.perf.avg_field_size, r->st.perf.avg_row_size, r->cb_errors, r->err_code,
            r->err_msg ? r->err_msg : "", (unsigned long long)r->err_row);
}

/* ------------------------------------------------------------------------ */
/* Single check + shrinking                                                  */
/* ------------------------------------------------------------------------ */
typedef struct {
    int mode; topts_t o; uint32_t feat;
    unsigned char *in; size_t len;
    size_t *cuts; size_t ncuts;
    int threads; size_t pchunk;   /* par/parfile modes */
} case_t;

static int check_case(const case_t *c, result_t *ref_out, result_t *act_out, size_t *at_row) {
    result_t ref, act;
    ref_parse(c->in, c->len, &c->o, &ref);
    g_par_chunk = c->pchunk ? c->pchunk : 16;
    run_sonic(c->mode, c->in, c->len, &c->o, c->cuts, c->ncuts, c->feat, c->threads, &act);
    size_t r = 0;
    int k = (c->o.max_field || c->o.max_row) ? K_OK : compare(&ref, &act, &c->o, &r);
    if (k == K_OK && is_par_mode(c->mode)) {
        result_t seq;
        run_sonic(M_WHOLE, c->in, c->len, &c->o, NULL, 0, c->feat, 0, &seq);
        k = compare_seq(&seq, &act);
        res_free(&seq);
    }
    if (at_row) *at_row = r;
    if (ref_out) *ref_out = ref; else res_free(&ref);
    if (act_out) *act_out = act; else res_free(&act);
    return k;
}

/* Build a candidate with bytes [a,b) removed; cut positions are remapped. */
static case_t remove_range(const case_t *c, size_t a, size_t b) {
    case_t n = *c;
    n.len = c->len - (b - a);
    n.in = malloc(n.len ? n.len : 1);
    memcpy(n.in, c->in, a);
    memcpy(n.in + a, c->in + b, c->len - b);
    n.cuts = malloc((c->ncuts ? c->ncuts : 1) * sizeof(size_t));
    n.ncuts = 0;
    for (size_t k = 0; k < c->ncuts; k++) {
        size_t p = c->cuts[k];
        if (p >= b) p -= (b - a); else if (p > a) p = a;
        if (p == 0 || p >= n.len) continue;
        if (n.ncuts && n.cuts[n.ncuts - 1] >= p) continue;
        n.cuts[n.ncuts++] = p;
    }
    return n;
}
static void case_free(case_t *c) { free(c->in); free(c->cuts); c->in = NULL; c->cuts = NULL; }

/* Shrinking predicate: same mismatch kind (and, under --ignore-known, the
 * candidate must keep its trailing newline so it can't drift into the
 * EOF-flush bug class). */
static bool still_fails(const case_t *c, int kind) {
    if (g_known && (c->len == 0 || c->in[c->len - 1] != '\n')) return false;
    return check_case(c, NULL, NULL, NULL) == kind;
}

static void shrink(case_t *c, int kind) {
    bool progress = true;
    while (progress) {
        progress = false;
        /* ddmin-style chunk removal */
        for (size_t gran = c->len / 2; gran >= 1; gran /= 2) {
            for (size_t a = 0; a + gran <= c->len; ) {
                case_t n = remove_range(c, a, a + gran);
                if (still_fails(&n, kind)) {
                    case_free(c); *c = n; progress = true;
                } else { case_free(&n); a += gran; }
            }
            if (gran == 1) break;
        }
        /* drop chunk cuts one at a time */
        for (size_t k = 0; k < c->ncuts; ) {
            case_t n = *c;
            n.in = malloc(c->len ? c->len : 1); memcpy(n.in, c->in, c->len);
            n.cuts = malloc(c->ncuts * sizeof(size_t));
            n.ncuts = 0;
            for (size_t j = 0; j < c->ncuts; j++) if (j != k) n.cuts[n.ncuts++] = c->cuts[j];
            if (still_fails(&n, kind)) { case_free(c); *c = n; progress = true; }
            else { case_free(&n); k++; }
        }
        /* simplify bytes toward 'a' (keeps structure-free bytes readable) */
        for (size_t i = 0; i < c->len; i++) {
            if (c->in[i] == 'a') continue;
            unsigned char save = c->in[i];
            c->in[i] = 'a';
            if (still_fails(c, kind)) progress = true;
            else c->in[i] = save;
        }
    }
}

static void report_case(const case_t *c, int kind) {
    result_t ref, act; size_t at;
    check_case(c, &ref, &act, &at);
    printf("MISMATCH kind=%s mode=%s at_row=%zu\n  opts: ", kind_name[kind], mode_name[c->mode], at);
    print_opts(stdout, &c->o, c->feat);
    printf("\n  input (%zu bytes): ", c->len);
    print_escaped(stdout, c->in, c->len);
    printf("\n");
    if (c->ncuts) {
        printf("  chunk cuts:");
        for (size_t k = 0; k < c->ncuts; k++) printf(" %zu", c->cuts[k]);
        printf("\n");
    }
    print_rows(stdout, "expected", &ref, g_check_offsets);
    print_rows(stdout, "actual  ", &act, g_check_offsets);
    if (is_par_mode(c->mode)) {
        result_t seq;
        g_par_chunk = c->pchunk ? c->pchunk : 16;
        run_sonic(M_WHOLE, c->in, c->len, &c->o, NULL, 0, c->feat, 0, &seq);
        printf("  parallel: threads=%d chunk=%zu\n", c->threads, c->pchunk);
        print_rows(stdout, "sequential", &seq, g_check_offsets);
        print_stats(stdout, "sequential", &seq);
        print_stats(stdout, "parallel  ", &act);
        res_free(&seq);
    }
    res_free(&ref); res_free(&act);
    /* same input, same options, other entry points (chunk modes: no cuts) */
    printf("  other entry points:");
    for (int m = 0; m < M_COUNT; m++) {
        if (m == c->mode) continue;
        case_t o = *c; o.mode = m;
        if (m != M_CHUNK && m != M_CHUNK_FINAL) o.ncuts = 0;
        int k2 = check_case(&o, NULL, NULL, NULL);
        printf(" %s=%s", mode_name[m], kind_name[k2]);
    }
    printf("\n");
}

/* ------------------------------------------------------------------------ */
/* Generator                                                                 */
/* ------------------------------------------------------------------------ */
static const char ALPHA[] = { 'a', ',', '"', '\r', '\n', ' ', '\t', ';' };

static void gen_unquoted(rng_t *r, bbuf_t *b, char delim, size_t n) {
    static const char safe[] = "abcxyz0123456789 \t;,";
    for (size_t i = 0; i < n; i++) {
        char ch = safe[rng_below(r, sizeof(safe) - 1)];
        if (ch == delim) ch = 'b';
        if (rng_chance(r, 3)) ch = '"';   /* literal mid-field quote (non-strict) */
        if (i == 0 && ch == '"') ch = 'q';
        bb_push(b, (unsigned char)ch);
    }
}
static void gen_quoted(rng_t *r, bbuf_t *b, char delim, size_t n) {
    bb_push(b, '"');
    for (size_t i = 0; i < n; i++) {
        switch (rng_below(r, 10)) {
        case 0: bb_push(b, (unsigned char)delim); break;
        case 1: bb_push(b, '\n'); break;
        case 2: bb_append(b, "\r\n", 2); break;
        case 3: bb_append(b, "\"\"", 2); break;
        case 4: bb_push(b, ' '); break;
        default: bb_push(b, (unsigned char)('a' + rng_below(r, 26))); break;
        }
    }
    bb_push(b, '"');
    if (rng_chance(r, 10)) bb_append(b, rng_chance(r, 50) ? " " : " \t", rng_chance(r, 50) ? 1 : 2);
}

static size_t field_len(rng_t *r) {
    switch (rng_below(r, 6)) {
    case 0: return 0;
    case 1: return 1 + rng_below(r, 3);
    case 2: return 1 + rng_below(r, 12);
    case 3: return 14 + rng_below(r, 6);       /* around 16 */
    case 4: return 28 + rng_below(r, 40);      /* around 32/64 */
    default: return 60 + rng_below(r, 140);    /* > 64, crosses chunk boundaries */
    }
}

static void gen_input(rng_t *r, const topts_t *o, bbuf_t *b) {
    b->n = 0;
    if (!g_no_bom && rng_chance(r, 8)) bb_append(b, "\xEF\xBB\xBF", 3);
    int style = (int)rng_below(r, 10);
    if (style < 3) {
        /* random bytes from the tiny alphabet */
        size_t n = rng_below(r, 4) == 0 ? rng_below(r, 8) : rng_below(r, 160);
        for (size_t i = 0; i < n; i++) {
            unsigned char ch = (unsigned char)ALPHA[rng_below(r, sizeof(ALPHA))];
            if (rng_chance(r, 1)) ch = 0xFF;
            bb_push(b, ch);
        }
    } else {
        /* structured rows, then optional mutation */
        size_t rows = 1 + rng_below(r, style == 9 ? 40 : 6);
        size_t ncols = 1 + rng_below(r, 5);
        const char *terms[] = { "\n", "\r\n", "\r" };
        int term_style = (int)rng_below(r, 4); /* 3 = mixed */
        for (size_t i = 0; i < rows; i++) {
            size_t nc = rng_chance(r, 80) ? ncols : 1 + rng_below(r, 6);
            if (rng_chance(r, 7)) nc = 0;  /* blank line */
            for (size_t j = 0; j < nc; j++) {
                if (j) bb_push(b, (unsigned char)(rng_chance(r, 95) ? o->delim : (o->delim == ',' ? ';' : ',')));
                if (rng_chance(r, 30)) gen_quoted(r, b, o->delim, field_len(r) / 2);
                else gen_unquoted(r, b, o->delim, field_len(r));
            }
            bool last = (i + 1 == rows);
            if (!last || rng_chance(r, 60)) {
                const char *t = terms[term_style == 3 ? rng_below(r, 3) : (size_t)term_style];
                bb_append(b, t, strlen(t));
            }
        }
        /* mutations */
        size_t muts = rng_chance(r, 50) ? 0 : 1 + rng_below(r, 4);
        for (size_t m = 0; m < muts && b->n; m++) {
            size_t pos = rng_below(r, b->n);
            unsigned char ch = (unsigned char)ALPHA[rng_below(r, sizeof(ALPHA))];
            switch (rng_below(r, 3)) {
            case 0: b->d[pos] = ch; break;
            case 1: bb_push(b, 0); memmove(b->d + pos + 1, b->d + pos, b->n - pos - 1); b->d[pos] = ch; break;
            case 2: memmove(b->d + pos, b->d + pos + 1, b->n - pos - 1); b->n--; break;
            }
        }
    }
    /* length targeting around SIMD/fast-path thresholds */
    if (rng_chance(r, 30)) {
        static const size_t targets[] = { 15, 16, 17, 31, 32, 33, 63, 64, 65, 66, 96, 127, 128, 129 };
        size_t t = targets[rng_below(r, sizeof(targets) / sizeof(targets[0]))];
        if (b->n > t) b->n = t;
        else while (b->n < t) bb_push(b, rng_chance(r, 80) ? 'a' : (unsigned char)o->delim);
    }
    /* --ignore-known: always end with a newline so the EOF-flush bugs
     * (trailing delimiter / pending quoted field at EOF) don't mask others */
    if (g_known && (b->n == 0 || b->d[b->n - 1] != '\n')) bb_push(b, '\n');
    /* rarely: large input to hit the mmap (>256 KiB) path */
    if (rng_chance(r, 1) && b->n > 0 && rng_chance(r, 20)) {
        size_t base = b->n;
        if (b->d[base - 1] != '\n') { bb_push(b, '\n'); base++; }
        unsigned char *row = malloc(base);
        memcpy(row, b->d, base);
        while (b->n < 270 * 1024) bb_append(b, row, base);
        free(row);
    }
}

static void gen_cuts(rng_t *r, size_t len, int mode, size_t **cuts, size_t *ncuts) {
    *cuts = malloc((len + 1) * sizeof(size_t));
    *ncuts = 0;
    if (len < 2) return;
    int style = (int)rng_below(r, 4);
    size_t pos = 0;
    for (;;) {
        size_t step;
        switch (style) {
        case 0: step = 1 + rng_below(r, 3); break;
        case 1: step = 1 + rng_below(r, 40); break;
        case 2: step = 1 + rng_below(r, 200); break;
        default: step = rng_chance(r, 50) ? 1 : 1 + rng_below(r, 70); break;
        }
        pos += step;
        if (pos >= len) break;
        (*cuts)[(*ncuts)++] = pos;
    }
    /* chunkfinal: often make the last chunk > 64 bytes so the fast path runs
     * with leftover state from previous chunks */
    if (mode == M_CHUNK_FINAL && len > 70 && rng_chance(r, 60)) {
        size_t lim = len - 65 - rng_below(r, len - 69);
        while (*ncuts && (*cuts)[*ncuts - 1] > lim) (*ncuts)--;
        if (lim > 0 && (*ncuts == 0 || (*cuts)[*ncuts - 1] < lim)) (*cuts)[(*ncuts)++] = lim;
    }
}

/* ------------------------------------------------------------------------ */
/* C-escape parser for --input                                               */
/* ------------------------------------------------------------------------ */
static size_t unescape(const char *s, unsigned char *out) {
    size_t n = 0;
    for (; *s; s++) {
        if (*s != '\\') { out[n++] = (unsigned char)*s; continue; }
        s++;
        switch (*s) {
        case 'n': out[n++] = '\n'; break;
        case 'r': out[n++] = '\r'; break;
        case 't': out[n++] = '\t'; break;
        case '0': out[n++] = 0; break;
        case 'x': {
            unsigned v = 0; int k = 0;
            while (k < 2 && s[1] && strchr("0123456789abcdefABCDEF", s[1])) {
                char h = *++s; v = v * 16 + (unsigned)(h <= '9' ? h - '0' : (h | 32) - 'a' + 10); k++;
            }
            out[n++] = (unsigned char)v; break;
        }
        case 0: return n;
        default: out[n++] = (unsigned char)*s; break;
        }
    }
    return n;
}

/* ------------------------------------------------------------------------ */
/* Audit checks (resource / API-level issues fuzzing can't express)          */
/* ------------------------------------------------------------------------ */
static void count_cb(const csv_row_t *row, void *ud) { (void)row; (*(size_t *)ud)++; }

static void audit(void) {
    printf("== audit ==\n");
    /* 1. field_data_pool growth across rows */
    {
        csv_parse_options_t po = csv_default_options();
        po.disable_mmap = true; po.buffer_size = 4096;
        csv_parser_t *p = csv_parser_create(&po);
        size_t rows = 0; csv_parser_set_row_callback(p, count_cb, &rows);
        const char *row = "\"ab\"\"cd\",x\n";
        size_t rl = strlen(row), N = 200000;
        char *buf = malloc(rl * N);
        for (size_t i = 0; i < N; i++) memcpy(buf + i * rl, row, rl);
        for (size_t off = 0; off < rl * N; off += 4096) {
            size_t n = rl * N - off < 4096 ? rl * N - off : 4096;
            csv_parse_buffer(p, buf + off, n, false);
        }
        csv_parse_buffer(p, "", 0, true);
        printf("[pool] %zu rows of %s: field_data_pool_size=%zu capacity=%zu (%s)\n", rows,
               "\"ab\"\"cd\",x", p->field_data_pool_size, p->field_data_pool_capacity,
               p->field_data_pool_size > 64 * 1024 ? "FAIL: grows with file" : "ok");
        csv_parser_destroy(p);
        free(buf);
    }
    /* 2. max_memory_kb uses a process-global counter */
    {
        csv_parse_options_t po = csv_default_options();
        csv_parser_t *big = csv_parser_create(&po);
        size_t rows = 0; csv_parser_set_row_callback(big, count_cb, &rows);
        size_t n = 4 * 1024 * 1024;
        char *s = malloc(n + 3); s[0] = '"'; memset(s + 1, 'x', n); s[n + 1] = '"'; s[n + 2] = 0;
        /* chunked: forces unparsed_buffer to hold ~4 MiB */
        csv_parse_buffer(big, s, n / 2, false);
        csv_parse_buffer(big, s + n / 2, n + 2 - n / 2, false);
        po.max_memory_kb = 1024;  /* 1 MiB limit for a tiny parse */
        csv_parser_t *small = csv_parser_create(&po);
        bbuf_t b = {0};
        for (int i = 0; i < 1000; i++) bb_append(&b, "a,", 2);   /* 1001 fields > 512 initial capacity */
        bb_push(&b, '\n');
        csv_error_t e = CSV_ERROR_INVALID_ARGS;
        if (small) {
            size_t r2 = 0; csv_parser_set_row_callback(small, count_cb, &r2);
            e = csv_parse_buffer(small, (const char *)b.d, b.n, true);
        }
        printf("[max_memory_kb] unrelated parser holding ~4 MiB (global counter %zu KiB); new parser with "
               "max_memory_kb=1024: create=%s parse=%s (%s)\n",
               csv_get_allocated_memory() / 1024, small ? "ok" : "NULL",
               small ? csv_error_string(e) : "-",
               (!small || e == CSV_ERROR_OUT_OF_MEMORY) ? "FAIL: limit counts other parsers" : "ok");
        csv_parser_destroy(small); csv_parser_destroy(big); free(s); free(b.d);
    }
    /* 3. csv_parse_string compares whole-string length to max_row_size */
    {
        csv_parse_options_t po = csv_default_options();
        po.max_row_size = 8;
        csv_parser_t *p = csv_parser_create(&po);
        size_t rows = 0; csv_parser_set_row_callback(p, count_cb, &rows);
        csv_error_t e1 = csv_parse_string(p, "abc\nabc\nabc\n");
        csv_parser_reset(p);
        csv_error_t e2 = csv_parse_buffer(p, "abc\nabc\nabc\n", 12, true);
        printf("[parse_string] max_row_size=8, 3 rows of 3 bytes: parse_string=%s parse_buffer=%s (%s)\n",
               csv_error_string(e1), csv_error_string(e2),
               e1 != e2 ? "FAIL: inconsistent" : "ok");
        csv_parser_destroy(p);
    }
    /* 4. total_bytes_processed after fast path */
    {
        csv_parser_t *p = csv_parser_create(NULL);
        const char *s1 = "aaaa,bbbb,cccc\naaaa,bbbb,cccc\naaaa,bbbb,cccc\naaaa,bbbb,cccc\naaaa,bbbb,cccc\n";
        csv_parse_buffer(p, s1, strlen(s1), true);
        uint64_t b1 = csv_parser_get_stats(p).total_bytes_processed;
        csv_parser_destroy(p);
        p = csv_parser_create(NULL);
        const char *s2 = "aaaa,bbbb,cccc\naaaa,bbbb,cccc\naaaa,bbbb,cccc\naaaa,bbbb,cccc\n\"aaa\",bbbb,cccc\n";
        csv_parse_buffer(p, s2, strlen(s2), true);
        uint64_t b2 = csv_parser_get_stats(p).total_bytes_processed;
        csv_parser_destroy(p);
        printf("[stats] total_bytes_processed: quote-free %zu-byte buffer=%llu, %zu-byte buffer w/ quote=%llu (%s)\n",
               strlen(s1), (unsigned long long)b1, strlen(s2), (unsigned long long)b2,
               b1 != strlen(s1) ? "FAIL" : "ok");
    }
    /* 5. Quadratic rescans + no max_field_size bound for a long pending field in streaming */
    {
        for (size_t mb = 2; mb <= 8; mb *= 2) {
            csv_parse_options_t po = csv_default_options();
            po.max_field_size = 1024;
            csv_parser_t *p = csv_parser_create(&po);
            size_t n = mb * 1024 * 1024;
            char *s = malloc(n); s[0] = '"'; memset(s + 1, 'x', n - 1);
            struct timespec t0, t1; clock_gettime(CLOCK_MONOTONIC, &t0);
            size_t maxcap = 0;
            csv_error_t e = CSV_OK;
            for (size_t off = 0; off < n && e == CSV_OK; off += 4096) {
                e = csv_parse_buffer(p, s + off, n - off < 4096 ? n - off : 4096, false);
                if (p->unparsed_capacity > maxcap) maxcap = p->unparsed_capacity;
            }
            clock_gettime(CLOCK_MONOTONIC, &t1);
            double ms = (t1.tv_sec - t0.tv_sec) * 1e3 + (t1.tv_nsec - t0.tv_nsec) / 1e6;
            printf("[stream-unclosed] %zu MiB unclosed quote in 4 KiB chunks, max_field_size=1024: "
                   "%.1f ms, unparsed_capacity peak=%zu KiB, err-before-final=%s\n",
                   mb, ms, maxcap / 1024, csv_error_string(e));
            csv_parser_destroy(p); free(s);
        }
    }
}

/* ------------------------------------------------------------------------ */
/* main                                                                      */
/* ------------------------------------------------------------------------ */
static uint32_t pick_features(rng_t *r, const char *spec) {
    if (!strcmp(spec, "native")) return g_native_features;
    if (strcmp(spec, "auto")) return (uint32_t)strtoul(spec, NULL, 0);
    uint32_t opts[8]; int n = 0;
    opts[n++] = g_native_features;
    if (g_native_features & CSV_SIMD_PCLMUL)
        opts[n++] = g_native_features & ~(uint32_t)CSV_SIMD_PCLMUL;
    if (g_native_features & CSV_SIMD_AVX512)
        opts[n++] = g_native_features & (CSV_SIMD_AVX2 | CSV_SIMD_AVX | CSV_SIMD_SSE4_2 | CSV_SIMD_PCLMUL);
    if (g_native_features & CSV_SIMD_AVX2)
        opts[n++] = g_native_features & (CSV_SIMD_AVX | CSV_SIMD_SSE4_2 | CSV_SIMD_PCLMUL);
    if (g_native_features & CSV_SIMD_AVX)
        opts[n++] = g_native_features & (CSV_SIMD_SSE4_2 | CSV_SIMD_PCLMUL);
    if (g_native_features & CSV_SIMD_SSE4_2)
        opts[n++] = CSV_SIMD_SSE4_2;
    opts[n++] = CSV_SIMD_NONE;
    return opts[rng_below(r, (size_t)n)];
}

static void random_opts(rng_t *r, topts_t *o) {
    o->delim = rng_chance(r, 75) ? ',' : ';';
    o->dq = rng_chance(r, 80);
    o->trim = rng_chance(r, 20);
    o->ign = rng_chance(r, 70);
    o->strict = rng_chance(r, 15);
    o->bufsize = rng_chance(r, 50) ? 64 * 1024 : 1 + rng_below(r, 200);
    o->max_field = o->max_row = 0;
}

typedef struct { int mode, kind; unsigned char *in; size_t len; } seen_t;

/* Dedupe key: minimized input with runs of 'a' collapsed, so the same bug
 * found with the quote at a different offset inside an 'a' run counts once. */
static size_t canon(const unsigned char *in, size_t n, unsigned char *out) {
    size_t k = 0;
    for (size_t i = 0; i < n; i++)
        if (!(in[i] == 'a' && k && out[k - 1] == 'a')) out[k++] = in[i];
    return k;
}

int main(int argc, char **argv) {
    uint64_t seed = 1, start = 0, iters = 10000;
    const char *feat_spec = "auto", *input = NULL, *modes_spec = NULL, *cuts_spec = NULL;
    int verbose = 0, max_fail = 20;
    int opt_threads = 0;          /* 0 = random per case */
    size_t opt_pchunk = 0;        /* 0 = random per case */
    bool do_audit = false;
    topts_t io = { ',', true, false, true, false, 64 * 1024, 0, 0 };
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
#define NEXT (i + 1 < argc ? argv[++i] : (fprintf(stderr, "missing value for %s\n", a), exit(2), ""))
        if (!strcmp(a, "--seed")) seed = strtoull(NEXT, NULL, 0);
        else if (!strcmp(a, "--start")) start = strtoull(NEXT, NULL, 0);
        else if (!strcmp(a, "--iters")) iters = strtoull(NEXT, NULL, 0);
        else if (!strcmp(a, "--features")) feat_spec = NEXT;
        else if (!strcmp(a, "--input")) input = NEXT;
        else if (!strcmp(a, "--modes")) modes_spec = NEXT;
        else if (!strcmp(a, "--cuts")) cuts_spec = NEXT;
        else if (!strcmp(a, "--max-fail")) max_fail = atoi(NEXT);
        else if (!strcmp(a, "--delim")) io.delim = NEXT[0];
        else if (!strcmp(a, "--no-ignore-empty")) io.ign = false;
        else if (!strcmp(a, "--no-double-quote")) io.dq = false;
        else if (!strcmp(a, "--trim")) io.trim = true;
        else if (!strcmp(a, "--strict")) io.strict = true;
        else if (!strcmp(a, "--bufsize")) io.bufsize = strtoull(NEXT, NULL, 0);
        else if (!strcmp(a, "--max-field")) io.max_field = strtoull(NEXT, NULL, 0);
        else if (!strcmp(a, "--max-row")) io.max_row = strtoull(NEXT, NULL, 0);
        else if (!strcmp(a, "--no-offsets")) g_check_offsets = false;
        else if (!strcmp(a, "--threads")) opt_threads = atoi(NEXT);
        else if (!strcmp(a, "--par-chunk")) opt_pchunk = strtoull(NEXT, NULL, 0);
        else if (!strcmp(a, "--ignore-known")) g_known = true;
        else if (!strcmp(a, "--audit")) do_audit = true;
        else if (!strcmp(a, "--no-bom")) g_no_bom = true;
        else if (!strcmp(a, "-v")) verbose = 1;
        else { fprintf(stderr, "unknown arg %s\n", a); return 2; }
    }
    bool mode_on[M_COUNT];
    for (int m = 0; m < M_COUNT; m++) mode_on[m] = modes_spec == NULL;
    if (modes_spec) {
        char tmp[256]; snprintf(tmp, sizeof(tmp), "%s", modes_spec);
        for (char *tok = strtok(tmp, ","); tok; tok = strtok(NULL, ","))
            for (int m = 0; m < M_COUNT; m++) if (!strcmp(tok, mode_name[m])) mode_on[m] = true;
    }

    setvbuf(stdout, NULL, _IOLBF, 0);
    g_native_features = csv_get_simd_features();
    snprintf(g_tmpfile, sizeof(g_tmpfile), "%s/sonicsv_fuzz_%d.csv",
             getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp", (int)getpid());
    printf("SonicSV differential fuzzer: native features=0x%X seed=%llu start=%llu iters=%llu\n",
           g_native_features, (unsigned long long)seed, (unsigned long long)start, (unsigned long long)iters);

    if (do_audit) { audit(); unlink(g_tmpfile); return 0; }

    if (input) {
        unsigned char *buf = malloc(strlen(input) + 1);
        size_t len = unescape(input, buf);
        rng_t r = { seed };
        int bad = 0;
        for (int m = 0; m < M_COUNT; m++) {
            if (!mode_on[m]) continue;
            case_t c = { m, io, pick_features(&r, strcmp(feat_spec, "auto") ? feat_spec : "native"),
                         buf, len, NULL, 0, opt_threads ? opt_threads : 4, opt_pchunk ? opt_pchunk : 16 };
            size_t cutbuf[256];
            if ((m == M_CHUNK || m == M_CHUNK_FINAL) && cuts_spec) {
                /* --cuts "3,10,17": chunk boundary offsets */
                const char *q = cuts_spec;
                while (*q && c.ncuts < 256) {
                    size_t v = strtoull(q, (char **)&q, 10);
                    if (v > 0 && v < len) cutbuf[c.ncuts++] = v;
                    while (*q == ',' || *q == ' ') q++;
                }
                c.cuts = cutbuf;
            }
            result_t ref, act; size_t at;
            int k = check_case(&c, &ref, &act, &at);
            printf("[%s] %s\n", mode_name[m], kind_name[k]);
            if (k || verbose) { print_rows(stdout, "expected", &ref, g_check_offsets); print_rows(stdout, "actual  ", &act, g_check_offsets); }
            bad |= k != 0;
            res_free(&ref); res_free(&act);
        }
        unlink(g_tmpfile);
        return bad;
    }

    seen_t *seen = calloc((size_t)max_fail + 1, sizeof(seen_t));
    int nseen = 0;
    uint64_t checks = 0;
    bbuf_t b = {0};
    for (uint64_t it = start; it < start + iters && nseen < max_fail; it++) {
        rng_t r = { seed * 0x100000001B3ull ^ (it * 0x9E3779B97F4A7C15ull) };
        rng_next(&r);
        topts_t o; random_opts(&r, &o);
        gen_input(&r, &o, &b);
        uint32_t feat = pick_features(&r, feat_spec);
        /* Parallel parameters come from their own stream so that adding the
         * parallel modes didn't change the cases of the other modes. */
        rng_t pr = { (seed + 0x5851F42D4C957F2Dull) ^ (it * 0xD1342543DE82EF95ull) };
        rng_next(&pr);
        int threads = opt_threads ? opt_threads : 2 + (int)rng_below(&pr, 7);
        size_t pchunk = opt_pchunk;
        if (!pchunk) {
            static const size_t sizes[] = { 1, 2, 3, 5, 8, 13, 16, 24, 32, 48, 64, 100, 200, 4096 };
            pchunk = sizes[rng_below(&pr, sizeof(sizes) / sizeof(sizes[0]))];
            if (b.n > 4096 && rng_chance(&pr, 50)) pchunk = 1024 + rng_below(&pr, 8192);
        }
        /* Size limits (errors in the middle of the input) for the par modes. */
        topts_t po = o;
        if (rng_chance(&pr, 25)) {
            if (rng_chance(&pr, 60)) po.max_field = 1 + rng_below(&pr, 40);
            else po.max_row = 1 + rng_below(&pr, 120);
        }
        for (int m = 0; m < M_COUNT; m++) {
            if (!mode_on[m]) continue;
            /* file/stream on big inputs only occasionally (slow) */
            case_t c = { m, is_par_mode(m) ? po : o, feat, NULL, b.n, NULL, 0, threads, pchunk };
            c.in = malloc(b.n ? b.n : 1); memcpy(c.in, b.d, b.n);
            if (m == M_CHUNK || m == M_CHUNK_FINAL) gen_cuts(&r, b.n, m, &c.cuts, &c.ncuts);
            else c.cuts = malloc(sizeof(size_t));
            checks++;
            int k = check_case(&c, NULL, NULL, NULL);
            if (k) {
                if (verbose) printf("iter %llu mode %s: %s (len %zu) -- shrinking\n",
                                    (unsigned long long)it, mode_name[m], kind_name[k], c.len);
                shrink(&c, k);
                bool dup = false;
                /* dedupe on (kind, canonical minimized input) across modes/options */
                unsigned char *key = malloc(c.len ? c.len : 1);
                size_t klen = canon(c.in, c.len, key);
                for (int s = 0; s < nseen; s++)
                    if (seen[s].kind == k && seen[s].len == klen &&
                        !memcmp(seen[s].in, key, klen)) dup = true;
                if (!dup) {
                    printf("\n#%d (seed=%llu iter=%llu; replay: --seed %llu --start %llu --iters 1)\n", nseen + 1,
                           (unsigned long long)seed, (unsigned long long)it,
                           (unsigned long long)seed, (unsigned long long)it);
                    report_case(&c, k);
                    seen[nseen].mode = m; seen[nseen].kind = k;
                    seen[nseen].in = key; key = NULL;
                    seen[nseen].len = klen;
                    nseen++;
                    fflush(stdout);
                }
                free(key);
            }
            case_free(&c);
            if (nseen >= max_fail) break;
        }
        if (verbose && (it - start) % 10000 == 0) { printf("... iter %llu\n", (unsigned long long)it); fflush(stdout); }
    }
    printf("\ndone: %llu checks, %d distinct minimized mismatches\n", (unsigned long long)checks, nseen);
    if (mode_on[M_PAR] || mode_on[M_PARFILE] || mode_on[M_PARU] || mode_on[M_PARUFILE])
        printf("parallel: %zu parses with workers, %zu chunks planned, %zu delivered from workers, "
               "%zu sequential fallbacks\n", csv_par_test_stats.runs, csv_par_test_stats.chunks,
               csv_par_test_stats.chunks_delivered, csv_par_test_stats.fallbacks);
    unlink(g_tmpfile);
    free(b.d);
    free(seen);
    return nseen ? 1 : 0;
}
