//! Shared harness, same protocol as adapters/bench.h.
use std::time::Instant;

#[derive(Default)]
pub struct Tally {
    pub rows: u64,
    pub fields: u64,
    pub bytes: u64,
    pub sum: u64,
}

pub fn run(parse: fn(&[u8], &mut Tally)) {
    let args: Vec<String> = std::env::args().collect();
    if args.len() != 4 {
        eprintln!("usage: {} FILE WARMUP ITERS", args[0]);
        std::process::exit(2);
    }
    let data = std::fs::read(&args[1]).expect("read file");
    let warmup: usize = args[2].parse().unwrap();
    let iters: usize = args[3].parse().unwrap();
    for i in 0..warmup + iters {
        let mut t = Tally::default();
        let t0 = Instant::now();
        parse(&data, &mut t);
        let ns = t0.elapsed().as_nanos();
        if i >= warmup {
            println!("{} {} {} {} {}", ns, t.rows, t.fields, t.bytes, t.sum);
        }
    }
}
