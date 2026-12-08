# Performance baseline

The numbers the vector work is measured against. Every row comes from `terila_bench`, a tool
that times one loop at a time on a fixed workload: warm-up run first, then several rounds, and
the table reports the median so a single slow round on a shared machine cannot move it.

## Running the bench

```
cmake --build out/build/x64-release --target terila_bench
cd out/build/x64-release
./terila_bench --input ../../../input
```

Options: `--input DIR` (default `input`), `--columns N` (default 8), `--samples N` (default
1 048 576), `--rounds N` (default 7), and `--backend scalar|sse2|avx2|avx512` to pin the
integer vector layer (`simd::pin_backend`) and compare the sets on the same loops. Without
`--backend` the bench runs whatever the machine dispatches to.

`TERILA_WORLDGEN_TIME=1 ./terila_bench --columns 1 --rounds 1` additionally logs the
generator's own stage timers for every column, which is where the breakdown below came from.

Comparing a change: rerun with the same flags on the same machine and compare the median. For
a kernel change, pin the same backend on both sides; for a change that touches the dispatched
path, run the default build.

## Baseline

- CPU: Intel64 Family 6 Model 141 Stepping 1, GenuineIntel
- OS: Windows, MSVC 19.52, Release (`/O2 /GL`), AVX2 compilation flags
- Vector set: AVX-512, 16 lanes
- Seed 1337, overworld, input data of this checkout
- 8 columns / 192 sections / 1 048 576 noise samples, 7 rounds

### Runtime dispatch (AVX-512 on this machine)

| case | work | median | mean | min | per item |
| --- | --- | --- | --- | --- | --- |
| column generation | 8 columns | 1151.807 ms | 1149.607 ms | 1090.314 ms | 143.9758 ms |
| section packing | 192 sections | 0.275 ms | 0.277 ms | 0.269 ms | 0.0014 ms |
| light engine (compute + packing) | 8 chunks | 8.457 ms | 8.452 ms | 8.175 ms | 1.0571 ms |
| heightmap settle scan | 128 columns | 0.193 ms | 0.193 ms | 0.189 ms | 0.0015 ms |
| noise sampler | 1048576 samples | 83.822 ms | 86.148 ms | 82.649 ms | 0.0001 ms |
| chunk packet encode | 8 chunks | 0.960 ms | 0.936 ms | 0.764 ms | 0.1200 ms |
| chunk packet write | 8 chunks | 0.089 ms | 0.098 ms | 0.084 ms | 0.0111 ms |
| chunk decode | 8 chunks | 1.767 ms | 1.790 ms | 1.668 ms | 0.2208 ms |

### Pinned to the scalar reference set

| case | work | median | mean | min | per item |
| --- | --- | --- | --- | --- | --- |
| column generation | 8 columns | 1183.543 ms | 1171.573 ms | 1081.049 ms | 147.9429 ms |
| section packing | 192 sections | 0.374 ms | 0.384 ms | 0.356 ms | 0.0019 ms |
| light engine (compute + packing) | 8 chunks | 7.946 ms | 7.904 ms | 7.713 ms | 0.9932 ms |
| heightmap settle scan | 128 columns | 0.435 ms | 0.435 ms | 0.430 ms | 0.0034 ms |
| noise sampler | 1048576 samples | 86.266 ms | 91.814 ms | 83.996 ms | 0.0001 ms |
| chunk packet encode | 8 chunks | 0.774 ms | 0.775 ms | 0.741 ms | 0.0967 ms |
| chunk packet write | 8 chunks | 0.097 ms | 0.103 ms | 0.079 ms | 0.0121 ms |
| chunk decode | 8 chunks | 1.589 ms | 1.610 ms | 1.505 ms | 0.1987 ms |

### Where a column's time goes

One column, first and second column of a fresh process, from the generator's stage timers:

| stage | first column | second column |
| --- | --- | --- |
| grid | 6.7 ms | 0.5 ms |
| fill | 21.6 ms | 3.3 ms |
| carve | 2.6 ms | 1.0 ms |
| structures | 84.5 ms | 0.0 ms |
| ores | 35.0 ms | 29.5 ms |
| trees | 29.8 ms | 0.1 ms |
| plants | 0.4 ms | 0.2 ms |
| heightmaps | 0.1 ms | 0.1 ms |
| sections | 4.1 ms | 3.8 ms |
| tops | 31.0 ms | 14.3 ms |
| light | 7.2 ms | 1.8 ms |

## What the baseline says

- Column generation is the cost that matters: ~144 ms per column here, and the stage table
  puts `structures`, `ores` and the `tops` walk on top. The packing and light work is three
  orders of magnitude cheaper, so a kernel change there cannot show up in a whole-column number
  — it has to be measured on its own case, which is what this table is for.
- The settle scan is the one loop where the width already pays: 0.435 ms scalar against
  0.193 ms dispatched (2.25x) for the same 128 column walks.
- Section packing benefits as well (0.374 → 0.275 ms), while encode and decode are slightly
  faster on the scalar set today: neither is written against the vector layer, so their rows
  should stay flat until one is.
- The first column of a process is much more expensive than the ones after it (structure and
  tree tables are read lazily), so a benchmark that times a cold column measures setup as much
  as generation. The bench warms up once before timing for that reason.
