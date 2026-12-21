/* SonicSV as a column reader: parse a file from disk and copy every field into
 * per-column string buffers (bytes + offsets, the layout Arrow uses), so the
 * result is comparable to what the dataframe readers build with all columns
 * forced to strings.
 *
 * Usage: columnar FILE WARMUP ITERS [parallel|unordered [THREADS]]
 *   (none)     one thread
 *   parallel   enable_parallel: workers parse, the calling thread builds the columns
 *   unordered  parallel_unordered: every worker builds its own set of columns, one
 *              table chunk per worker, as the dataframe readers return chunked columns
 *   THREADS    worker threads (default: one per online CPU) */
#define SONICSV_IMPLEMENTATION
#include "sonicsv.h"
#include "bench.h"

/* One string column: the bytes of its values back to back, and the end offset
 * of each value (32-bit, as in Arrow's string type). */
typedef struct { char *data; size_t len, cap; uint32_t *off; size_t n, ocap; } col_t;
typedef struct { col_t *cols; size_t ncols; uint64_t rows, fields; } table_t;

/* One table per worker, padded apart so the workers do not share cache lines. */
typedef struct { table_t t; char pad[128]; } worker_table_t;

static void col_grow(col_t *c, size_t size) {
    if (c->len + size > UINT32_MAX) { fprintf(stderr, "column too large for 32-bit offsets\n"); exit(1); }
    if (c->len + size > c->cap) {
        c->cap = (c->cap ? c->cap * 2 : 1 << 16) + size;
        c->data = (char *)realloc(c->data, c->cap);
        if (!c->data) { perror("realloc"); exit(1); }
    }
    if (c->n == c->ocap) {
        c->ocap = c->ocap ? c->ocap * 2 : 1 << 12;
        c->off = (uint32_t *)realloc(c->off, c->ocap * sizeof(uint32_t));
        if (!c->off) { perror("realloc"); exit(1); }
    }
}

/* Most CSV fields are a few bytes long, where a call to memcpy costs more than
 * the copy: values of up to 16 bytes are copied with two overlapping loads and
 * stores, which never read or write outside [0, n). */
static inline void copy_value(char *dst, const char *src, size_t n) {
    if (n > 16) {
        memcpy(dst, src, n);
    } else if (n >= 8) {
        uint64_t a, b;
        memcpy(&a, src, 8); memcpy(&b, src + n - 8, 8);
        memcpy(dst, &a, 8); memcpy(dst + n - 8, &b, 8);
    } else if (n >= 4) {
        uint32_t a, b;
        memcpy(&a, src, 4); memcpy(&b, src + n - 4, 4);
        memcpy(dst, &a, 4); memcpy(dst + n - 4, &b, 4);
    } else if (n) {
        dst[0] = src[0];
        dst[n >> 1] = src[n >> 1];
        dst[n - 1] = src[n - 1];
    }
}

static void on_row(const csv_row_t *row, void *user) {
    table_t *t = &((worker_table_t *)user)[row->worker].t;
    const size_t nf = row->num_fields;
    if (nf > t->ncols) {
        t->cols = (col_t *)realloc(t->cols, nf * sizeof(col_t));
        memset(t->cols + t->ncols, 0, (nf - t->ncols) * sizeof(col_t));
        t->ncols = nf;
    }
    const csv_field_t *f = row->fields;
    col_t *c = t->cols;
    for (size_t i = 0; i < nf; i++, f++, c++) {
        const size_t size = f->size;
        if (c->len + size > c->cap || c->n == c->ocap) col_grow(c, size);
        copy_value(c->data + c->len, f->data, size);
        c->len += size;
        c->off[c->n++] = (uint32_t)c->len;
    }
    t->rows++;
    t->fields += nf;
}

int main(int argc, char **argv) {
    if (argc < 4) { fprintf(stderr, "usage: %s FILE WARMUP ITERS [parallel|unordered [THREADS]]\n", argv[0]); return 2; }
    int warmup = atoi(argv[2]), iters = atoi(argv[3]);
    csv_parse_options_t opts = csv_default_options();
    if (argc > 4) {
        opts.enable_parallel = true;
        opts.num_threads = argc > 5 ? atoi(argv[5]) : 0;
        opts.parallel_unordered = strcmp(argv[4], "unordered") == 0;
    }
    worker_table_t *tables = (worker_table_t *)calloc(SONICSV_PARALLEL_MAX_THREADS, sizeof(worker_table_t));
    for (int i = 0; i < warmup + iters; i++) {
        memset(tables, 0, SONICSV_PARALLEL_MAX_THREADS * sizeof(worker_table_t));
        uint64_t t0 = bench_now_ns();
        csv_parser_t *p = csv_parser_create(&opts);
        csv_parser_set_row_callback(p, on_row, tables);
        if (csv_parse_file(p, argv[1]) != CSV_OK) { fprintf(stderr, "sonicsv: parse error\n"); return 1; }
        csv_parser_destroy(p);
        uint64_t t1 = bench_now_ns();
        uint64_t rows = 0, fields = 0;
        for (int w = 0; w < SONICSV_PARALLEL_MAX_THREADS; w++) {
            table_t *t = &tables[w].t;
            rows += t->rows;
            fields += t->fields;
            for (size_t c = 0; c < t->ncols; c++) { free(t->cols[c].data); free(t->cols[c].off); }
            free(t->cols);
        }
        if (i >= warmup) printf("%llu %llu %llu\n", (unsigned long long)(t1 - t0), (unsigned long long)rows, (unsigned long long)fields);
    }
    free(tables);
    return 0;
}
