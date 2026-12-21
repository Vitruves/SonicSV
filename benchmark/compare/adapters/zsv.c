#include <zsv.h>
#include "bench.h"

/* zsv pulls its input through a read callback; this one serves the in-memory file. */
typedef struct { const unsigned char *p; size_t left; } mem_t;

static size_t mem_read(void *restrict dst, size_t n, size_t size, void *restrict ctx) {
    mem_t *m = (mem_t *)ctx;
    size_t want = n * size;
    if (want > m->left) want = m->left;
    memcpy(dst, m->p, want);
    m->p += want;
    m->left -= want;
    return n ? want / n : 0;
}

typedef struct { zsv_parser p; bench_tally_t *t; } ctx_t;

/* Push API: zsv calls this once per row. (The pull API, zsv_next_row, measured slower.) */
static void on_row(void *user) {
    ctx_t *c = (ctx_t *)user;
    bench_tally_t *t = c->t;
    size_t n = zsv_cell_count(c->p);
    t->rows++;
    t->fields += n;
    for (size_t i = 0; i < n; i++) {
        struct zsv_cell cell = zsv_get_cell(c->p, i);
        t->bytes += cell.len;
        if (cell.len) t->sum += cell.str[0];
    }
}

static void parse(const unsigned char *data, size_t size, bench_tally_t *t) {
    mem_t m = {data, size};
    ctx_t c = {NULL, t};
    struct zsv_opts opts = {0};
    opts.read = mem_read;
    opts.stream = &m;
    opts.row_handler = on_row;
    opts.ctx = &c;
    c.p = zsv_new(&opts);
    if (!c.p) { fprintf(stderr, "zsv: cannot create parser\n"); exit(1); }
    while (zsv_parse_more(c.p) == zsv_status_ok) {}
    zsv_finish(c.p);
    zsv_delete(c.p);
}

int main(int argc, char **argv) { return bench_main(argc, argv, parse); }
