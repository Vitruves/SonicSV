#include <csv.h>
#include "bench.h"

static void on_field(void *s, size_t len, void *user) {
    bench_tally_t *t = (bench_tally_t *)user;
    t->fields++;
    t->bytes += len;
    if (len) t->sum += *(unsigned char *)s;
}

static void on_row(int c, void *user) {
    (void)c;
    ((bench_tally_t *)user)->rows++;
}

static void parse(const unsigned char *data, size_t size, bench_tally_t *t) {
    struct csv_parser p;
    csv_init(&p, 0);
    if (csv_parse(&p, data, size, on_field, on_row, t) != size) { fprintf(stderr, "libcsv: %s\n", csv_strerror(csv_error(&p))); exit(1); }
    csv_fini(&p, on_field, on_row, t);
    csv_free(&p);
}

int main(int argc, char **argv) { return bench_main(argc, argv, parse); }
