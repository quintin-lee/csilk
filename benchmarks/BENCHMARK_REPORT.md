# csilk Performance Benchmark Report

> **Date**: 2026-12-09
> **Version**: 2.0.0 (`1f0bfc9f`)
> **Hardware**: 13th Gen Intel(R) Core(TM) i9-13900HX (32 logical cores), Linux `6.12.117-1-MANJARO` (`x86_64`)
> **Compiler / Profile**: GCC 16.2.1 (`-DCMAKE_BUILD_TYPE=Release -DCSILK_ENABLE_NATIVE_ARCH=ON`)
> **Raw Artifact**: [`benchmarks/results/builtin-latest.json`](results/builtin-latest.json)

## Methodology

- **Reproducible Built-in Suite**: Executed via [`scripts/run_microbenchmarks.py`](../scripts/run_microbenchmarks.py) (or `./scripts/run_benchmarks.sh --builtin`) sequentially to avoid cross-process CPU contention.
- **Backends Tested**: Default `libuv` (`v2.0.0`); native Linux `-DCSILK_USE_URING=ON` reference numbers below are retained from `v1.2.0`.
- **External `wrk` Suite**: Preserved via `./scripts/run_benchmarks.sh --save` (executed in `.github/workflows/bench.yml` on `ubuntu-24.04` runners where `wrk` is installed).

## v2.0.0 Reproducible Measured Results (`libuv`)

### 1. Real TCP HTTP/1.1 End-to-End (`test_http1_e2e_bench`, 4 keep-alive clients × 5 rounds)

| Backend | Workers | Requests | Throughput (QPS ± 95% CI) | P50 Latency | P95 Latency | P99 Latency | Errors |
|:---|:---:|:---:|:---:|:---:|:---:|:---:|:---:|
| `libuv` | 1 | 5,000 | 141,845.80 ± 21,082.65 | 22.01 us | 45.25 us | 51.06 us | 0 |
| `libuv` | 2 | 5,000 | 171,262.25 ± 17,143.52 | 15.35 us | 30.35 us | 38.38 us | 0 |
| `libuv` | 4 | 5,000 | 241,284.20 ± 31,450.38 | 10.05 us | 29.58 us | 31.11 us | 0 |
| `libuv` | 8 | 5,000 | 200,694.55 ± 26,957.09 | 9.65 us | 17.06 us | 25.58 us | 0 |

### 2. Core Subsystem Microbenchmarks (`libuv` Release + `-march=native`)

| Subsystem | Workload | Measured Result |
|:---|:---|:---|
| HTTP/1.1 Parse + Route + Serialize (`test_http1_pipeline_bench`) | `parse_tiny` / `router_match` / `response_serialize` | 111.37 ns / 49.79 ns / 38.24 ns per op |
| HTTP/2 Stream Hash Map (`test_h2_stream_bench`) | Pool cycle / 10–10,000 stream lookup | 65.03 ns/cycle / 5.03–9.60 ns/lookup (median) |
| Small-Vector Router Trie (`test_router_bench`) | 100 / 1,000 / 10,000 routes | 165.51 ns / 231.73 ns / 283.96 ns per lookup |
| Bump-Pointer Arena (`test_arena_bench`) | 8 B / 32 B / 128 B / 1024 B alloc | 1.19 ns / 1.64 ns / 2.46 ns / 5.44 ns (837.3 M ops/s peak) |
| Interned Header Map (`test_header_map_bench`) | Interned ID vs Legacy `strcasecmp` | 16.09 ns/req vs 79.24 ns/req (4.92× faster) |
| JSON Value Accessor (`test_json_accessor_bench`) | Value Object / Pointer View | 21.04 ns (47.5 M ops/s) / 17.49 ns (57.2 M ops/s) |
| Lock-Free Dispatch (`test_dispatch_bench`) | 1 / 8 / 32 / 128 producers | 3.07M / 7.96M / 10.76M / 9.37M dispatch ops/s |
| Concurrent Server Stats (`test_server_stats_bench`) | 8 workers, 4 reader threads | 4.67 M queries/sec (857.41 ns/query) |

### 3. Historical Linux Native `io_uring` Reference (`v1.2.0` / `15ce49eb`, `CSILK_USE_URING=ON`)

| Scenario | Requests / Conns | Throughput (req/s) | P50 | P95 | P99 |
|:---|:---:|:---:|:---:|:---:|:---:|
| Hello World (Small) | 1,000 / 1 | 52,962.09 | 19.0 us | 20.0 us | 116.4 us |
| Hello World (KeepAlive) | 2,000 / 4 | 215,906.97 | 16.8 us | 18.7 us | 26.8 us |
| 1KB Payload Response | 2,000 / 4 | 293,669.93 | 11.8 us | 14.3 us | 25.1 us |
| 10K Concurrent Batch | 4,000 / 8 | 184,280.35 | 40.8 us | 55.3 us | 59.8 us |
| High-Load KeepAlive (5K) | 4,992 / 16 | 239,225.19 | 63.7 us | 67.8 us | 86.1 us |

## Reproducing Locally

```bash
# Built-in Release + -march=native benchmark suite (produces benchmarks/results/builtin-latest.json)
./scripts/run_benchmarks.sh --builtin

# Or compare both libuv and native io_uring Release builds directly:
python3 scripts/run_microbenchmarks.py \
  --uv-build-dir /tmp/bench_uv \
  --uring-build-dir /tmp/bench_uring \
  --output benchmarks/results/builtin-latest.json

# External wrk load test suite (requires wrk installed):
./scripts/run_benchmarks.sh --save
```

> Historical note: Earlier `v0.5.0`/`v1.0.0-rc` `wrk` runs are archived in [`benchmarks/results/*.txt`](results/) and [`benchmarks/COMPARATIVE_BENCHMARK_WHITEPAPER.md`](COMPARATIVE_BENCHMARK_WHITEPAPER.md) for reference.

## Further Reading

| Document | Content |
|:---------|:--------|
| [Benchmarking Guide](README.md) | Built-in and `wrk`/`wrk2` suite usage, scenario tuning, bottleneck diagnosis |
| [Performance Tuning Guide](../docs/en/performance-tuning.md) | Compiler flags, kernel tuning, PGO |
| [Architecture Whitepaper](../docs/en/architecture.md) | Zero-copy, lock-free design |
