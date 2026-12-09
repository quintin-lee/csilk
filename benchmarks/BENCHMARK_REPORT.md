# csilk Performance Benchmark Report

> **Date**: 2026-12-09
> **Version**: 2.0.1 (`7f38d97f`)
> **Hardware**: 13th Gen Intel(R) Core(TM) i9-13900HX (32 logical cores: 8 P-cores + 16 E-cores), Linux `6.12.117-1-MANJARO` (`x86_64`)
> **Compiler / Profile**: GCC 16.2.1 (`-DCMAKE_BUILD_TYPE=Release -DCSILK_ENABLE_NATIVE_ARCH=ON`)
> **Raw Artifact**: [`benchmarks/results/builtin-latest.json`](results/builtin-latest.json)

## Methodology

- **Reproducible Built-in Suite**: Executed via [`scripts/run_microbenchmarks.py`](../scripts/run_microbenchmarks.py) (or `./scripts/run_benchmarks.sh --builtin`) sequentially to avoid cross-process CPU contention.
- **Backends Tested**: Default `libuv` (`v2.0.1`); native Linux `-DCSILK_USE_URING=ON` reference numbers below are retained from `v1.2.0`.
- **External `wrk` Suite**: Preserved via `./scripts/run_benchmarks.sh --save` (executed in `.github/workflows/bench.yml` on `ubuntu-24.04` runners where `wrk` is installed).

## Key 8-Worker & HTTP/2 Scaling Improvements

1. **Physical-Core-First Pinning & Uniform `SO_REUSEPORT`**: Linux `sysfs` topology discovery pins Worker 0 and worker threads `1..N-1` onto distinct physical P-cores before SMT siblings or E-cores, and removes `SO_INCOMING_CPU` listener steering so kernel 4-tuple hashing balances connections evenly across all 8 workers.
2. **Cache-Line-Isolated RCU & Hook Fast-Path**: `csilk_rcu_slot_t` is packed to an exact 64 bytes with stride-3 probing and cache-line padding around `reader_slots[0]` and `active_connections`; `_csilk_trigger_hooks()` skips RCU acquire/release fences when no hooks are registered.
3. **Zero-Malloc Hot-Path Responses**: HTTP/1.1 responses (`<= 2048` B) serialize into an inline per-client buffer (`primary_write_buf`) without `malloc`/`free`, and empty response header tables skip bucket scans.
4. **HTTP/2 & TLS Frame Batching**: `csilk_h2_process_data()` batches multiplexed `HEADERS` + `DATA` frames across streams into single `flush_tls_write()` submissions (`16 KB` BIO drain / inline `primary_write_buf`), replaces string-keyed stream offset lookups with `c->h2_body_offset`, and parses `:method`/`:path` in-place on the stream arena.

## v2.0.1 Reproducible Measured Results (`libuv`)

### 1. Real TCP HTTP/1.1 End-to-End (`test_http1_e2e_bench`, 64 keep-alive clients × 5 rounds, 320,000 reqs/tier)

| Backend | Workers | Requests | Throughput (QPS ± 95% CI) | P50 Latency | P95 Latency | P99 Latency | Errors |
|:---|:---:|:---:|:---:|:---:|:---:|:---:|:---:|
| `libuv` | 1 | 320,000 | 290,288.91 ± 17,772.12 | 210.63 us | 241.09 us | 470.96 us | 0 |
| `libuv` | 2 | 320,000 | 494,192.39 ± 16,069.49 | 125.47 us | 136.40 us | 165.28 us | 0 |
| `libuv` | 4 | 320,000 | 792,176.55 ± 127,066.07 | 65.98 us | 130.89 us | 185.16 us | 0 |
| `libuv` | 8 | 320,000 | 1,303,098.45 ± 128,804.46 | 32.82 us | 71.60 us | 95.69 us | 0 |

### 2. Real TCP HTTP/2 End-to-End (`test_h2_e2e_bench`, TLS 1.3 + ALPN `h2`, 32 clients × 5 rounds, 80,000 reqs/tier)

#### Worker Scaling (16 concurrent streams/connection)

| Backend | Workers | Streams/Conn | Requests | Throughput (QPS ± 95% CI) | P50 Latency | P95 Latency | P99 Latency | Errors |
|:---|:---:|:---:|:---:|:---:|:---:|:---:|:---:|:---:|
| `libuv` | 1 | 16 | 80,000 | 521,099.91 ± 25,878.87 | 886.64 us | 1.68 ms | 1.91 ms | 0 |
| `libuv` | 2 | 16 | 80,000 | 1,016,338.75 ± 8,698.98 | 418.85 us | 853.12 us | 872.03 us | 0 |
| `libuv` | 4 | 16 | 80,000 | 1,330,016.63 ± 25,797.38 | 271.77 us | 602.43 us | 649.86 us | 0 |
| `libuv` | 8 | 16 | 80,000 | 1,762,960.48 ± 661,087.62 | 191.44 us | 448.51 us | 653.53 us | 0 |

#### Stream Multiplexing Sweep (8 workers, 32 TLS connections)

| Backend | Workers | Streams/Conn | Requests | Throughput (QPS ± 95% CI) | P50 Latency | P95 Latency | P99 Latency | Errors |
|:---|:---:|:---:|:---:|:---:|:---:|:---:|:---:|:---:|
| `libuv` | 8 | 1 | 80,000 | 648,615.48 ± 126,092.91 | 31.89 us | 74.85 us | 107.99 us | 0 |
| `libuv` | 8 | 8 | 80,000 | 1,298,793.54 ± 399,631.60 | 140.93 us | 304.44 us | 372.95 us | 0 |
| `libuv` | 8 | 16 | 80,000 | 1,762,960.48 ± 661,087.62 | 191.44 us | 448.51 us | 653.53 us | 0 |
| `libuv` | 8 | 64 | 80,000 | 1,689,076.49 ± 229,628.01 | 614.96 us | 1.51 ms | 1.90 ms | 0 |

### 3. Core Subsystem Microbenchmarks (`libuv` Release + `-march=native`)

| Subsystem | Workload | Measured Result |
|:---|:---|:---|
| HTTP/1.1 Parse + Route + Serialize (`test_http1_pipeline_bench`) | `parse_tiny` / `router_match` / `response_serialize` | 116.92 ns / 51.94 ns / 37.55 ns per op |
| HTTP/2 Stream Hash Map (`test_h2_stream_bench`) | Pool cycle / 10–10,000 stream lookup | 40.41 ns/cycle / 4.89–9.67 ns/lookup (median) |
| Small-Vector Router Trie (`test_router_bench`) | 100 / 1,000 / 10,000 routes | 169.77 ns / 226.58 ns / 277.34 ns per lookup |
| Bump-Pointer Arena (`test_arena_bench`) | 8 B / 32 B / 128 B / 1024 B alloc | 1.23 ns / 1.69 ns / 2.44 ns / 5.28 ns (815.4 M ops/s peak) |
| Interned Header Map (`test_header_map_bench`) | Interned ID vs Legacy `strcasecmp` | 15.29 ns/req vs 77.66 ns/req (5.08× faster) |
| JSON Value Accessor (`test_json_accessor_bench`) | Value Object / Pointer View | 17.82 ns (56.1 M ops/s) / 18.11 ns (55.2 M ops/s) |
| Lock-Free Dispatch (`test_dispatch_bench`) | 1 / 8 / 32 / 128 producers | 3.33M / 9.06M / 8.68M / 7.30M dispatch ops/s |
| Concurrent Server Stats (`test_server_stats_bench`) | 8 workers, 4 reader threads | 4.59 M queries/sec (871.94 ns/query) |

### 4. Historical Linux Native `io_uring` Reference (`v1.2.0` / `15ce49eb`, `CSILK_USE_URING=ON`)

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
