#include "csv.hpp"
extern "C" {
#include "bench.h"
}

static void parse(const unsigned char *data, size_t size, bench_tally_t *t) {
    csv::CSVFormat format;
    format.delimiter(',').no_header().variable_columns(csv::VariableColumnPolicy::KEEP);
    csv::CSVReader reader = csv::parse_unsafe(csv::string_view(reinterpret_cast<const char *>(data), size), format);
    for (csv::CSVRow &row : reader) {
        t->rows++;
        for (csv::CSVField field : row) {
            csv::string_view sv = field.get_sv();
            t->fields++;
            t->bytes += sv.size();
            if (!sv.empty()) t->sum += static_cast<unsigned char>(sv[0]);
        }
    }
}

int main(int argc, char **argv) { return bench_main(argc, argv, parse); }
