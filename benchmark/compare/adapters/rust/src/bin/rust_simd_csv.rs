use sonicsv_bench_rust::{run, Tally};

fn parse(data: &[u8], t: &mut Tally) {
    let mut reader = simd_csv::ReaderBuilder::new().has_headers(false).flexible(true).from_reader(data);
    let mut record = simd_csv::ByteRecord::new();
    while reader.read_byte_record(&mut record).expect("simd-csv") {
        t.rows += 1;
        for field in record.iter() {
            t.fields += 1;
            t.bytes += field.len() as u64;
            if let Some(b) = field.first() {
                t.sum += *b as u64;
            }
        }
    }
}

fn main() {
    run(parse);
}
