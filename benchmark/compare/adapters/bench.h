/* Shared harness for the native adapters: load the file into memory, run the
 * parse function, print one line per timed iteration:
 *   <nanoseconds> <rows> <fields> <field bytes> <sum of first bytes>
 * The tally is the workload every adapter performs: visit every decoded field,
 * add its length, read its first byte. Equal tallies mean equal work. */
#ifndef SONICSV_BENCH_H
#define SONICSV_BENCH_H

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

typedef struct {
    uint64_t rows, fields, bytes, sum;
} bench_tally_t;

typedef void (*bench_parse_fn)(const unsigned char *data, size_t size, bench_tally_t *tally);

static uint64_t bench_now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

static unsigned char *bench_load(const char *path, size_t *size) {
    FILE *f = fopen(path, "rb");
    if (!f) { perror(path); exit(1); }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    unsigned char *data = (unsigned char *)malloc((size_t)n + 64);
    if (!data || fread(data, 1, (size_t)n, f) != (size_t)n) { fprintf(stderr, "read failed: %s\n", path); exit(1); }
    memset(data + n, 0, 64);
    fclose(f);
    *size = (size_t)n;
    return data;
}

static int bench_main(int argc, char **argv, bench_parse_fn parse) {
    if (argc != 4) { fprintf(stderr, "usage: %s FILE WARMUP ITERS\n", argv[0]); return 2; }
    size_t size;
    unsigned char *data = bench_load(argv[1], &size);
    int warmup = atoi(argv[2]), iters = atoi(argv[3]);
    for (int i = 0; i < warmup + iters; i++) {
        bench_tally_t t = {0, 0, 0, 0};
        uint64_t t0 = bench_now_ns();
        parse(data, size, &t);
        uint64_t t1 = bench_now_ns();
        if (i >= warmup)
            printf("%llu %llu %llu %llu %llu\n", (unsigned long long)(t1 - t0), (unsigned long long)t.rows,
                   (unsigned long long)t.fields, (unsigned long long)t.bytes, (unsigned long long)t.sum);
    }
    free(data);
    return 0;
}

#endif
