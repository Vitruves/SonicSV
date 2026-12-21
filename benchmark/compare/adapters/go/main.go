// Go standard library encoding/csv, same protocol as adapters/bench.h.
package main

import (
	"bytes"
	"encoding/csv"
	"fmt"
	"io"
	"os"
	"strconv"
	"time"
)

func parse(data []byte) (rows, fields, size, sum uint64) {
	r := csv.NewReader(bytes.NewReader(data))
	r.ReuseRecord = true
	r.FieldsPerRecord = -1
	for {
		rec, err := r.Read()
		if err == io.EOF {
			return
		}
		if err != nil {
			fmt.Fprintln(os.Stderr, "encoding/csv:", err)
			os.Exit(1)
		}
		rows++
		fields += uint64(len(rec))
		for _, f := range rec {
			size += uint64(len(f))
			if len(f) > 0 {
				sum += uint64(f[0])
			}
		}
	}
}

func main() {
	if len(os.Args) != 4 {
		fmt.Fprintln(os.Stderr, "usage: go_csv FILE WARMUP ITERS")
		os.Exit(2)
	}
	data, err := os.ReadFile(os.Args[1])
	if err != nil {
		panic(err)
	}
	warmup, _ := strconv.Atoi(os.Args[2])
	iters, _ := strconv.Atoi(os.Args[3])
	for i := 0; i < warmup+iters; i++ {
		t0 := time.Now()
		rows, fields, size, sum := parse(data)
		ns := time.Since(t0).Nanoseconds()
		if i >= warmup {
			fmt.Println(ns, rows, fields, size, sum)
		}
	}
}
