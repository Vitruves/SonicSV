#define SONICSV_IMPLEMENTATION
#include "sonicsv.h"
#include "bench.h"

static void on_row(const csv_row_t *row, void *user) {
    bench_tally_t *t = (bench_tally_t *)user;
    t->rows++;
    t->fields += row->num_fields;
    for (size_t i = 0; i < row->num_fields; i++) {
        const csv_field_t *f = &row->fields[i];
        t->bytes += f->size;
        if (f->size) t->sum += (unsigned char)f->data[0];
    }
}

static void parse(const unsigned char *data, size_t size, bench_tally_t *t) {
    csv_parser_t *p = csv_parser_create(NULL);
    csv_parser_set_row_callback(p, on_row, t);
    if (csv_parse_buffer(p, (const char *)data, size, true) != CSV_OK) { fprintf(stderr, "sonicsv: parse error\n"); exit(1); }
    csv_parser_destroy(p);
}

int main(int argc, char **argv) { return bench_main(argc, argv, parse); }
