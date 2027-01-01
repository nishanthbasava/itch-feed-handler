# itch-feed-handler

[![CI](https://github.com/nishanthbasava/itch-feed-handler/actions/workflows/ci.yml/badge.svg)](https://github.com/nishanthbasava/itch-feed-handler/actions/workflows/ci.yml)

A Nasdaq TotalView-ITCH 5.0 feed handler and GPU backtester in C++20: it
decodes the exchange's binary market-data protocol, maintains the limit
order book of every stock — replaying a full trading day of 282 million
messages in about half a minute — and backtests 4.2 million strategy
variants over that day in 3.5 seconds on one T4, bit-identical to the CPU.

The library is header-only, under `include/itchbook/`; the CUDA sweep in
`cuda/` is the one compiled piece. There is no framework and no dependency
beyond the standard library; GoogleTest is fetched for the tests only.

## What it does

```
capture file ── file_reader ──┐
                              ├── parser ── book_builder ── order books
UDP packets ─── moldudp64 ────┘                │
                                               └── bbo_tap ── your strategy
```

| header | job |
|---|---|
| `endian.hpp` | big-endian integer reads, the wire's byte order |
| `messages.hpp` | message types, decoded event structs, the length table |
| `parser.hpp` | one wire message → one typed event, static dispatch to a handler |
| `file_reader.hpp` | mmap a capture file, walk its length-prefixed framing |
| `moldudp64.hpp` | the UDP envelope: sessions, sequence numbers, gap detection |
| `order_map.hpp` | every live order by id — open addressing, backward-shift deletion |
| `order_book.hpp` | per-stock price levels as sorted vectors, best price at the back |
| `book_builder.hpp` | applies events to the market, counts what could not be applied |
| `directory.hpp` | locate code ↔ ticker, from the day's stock directory |
| `bbo_tap.hpp` | calls a listener whenever a stock's best bid or offer changes |
| `bars.hpp` | samples each stock's BBO into fixed-interval bars |
| `bars_file.hpp` | the bar file: a day of sampled books, mmap-able, stock-major |
| `strategy.hpp` | EMA mean reversion, one `__host__ __device__` step per bar |
| `sweep.hpp` | every (stock, parameter set) backtest, on a thread pool |
| `cuda/sweep_cuda.cu` | the same sweep on a GPU, one thread per backtest |

## Build and test

CMake presets drive everything (CMake ≥ 3.25):

```sh
cmake --workflow --preset release   # optimized; use for all measurements
cmake --workflow --preset debug     # ASan + UBSan
cmake --workflow --preset tsan      # ThreadSanitizer
```

Each workflow configures, builds, and runs the test suite. CI runs all
three on Linux GCC, the debug preset on Apple Clang, a libFuzzer burst
over the parser on Linux Clang (`fuzz/feed_fuzzer.cpp` — the target exists
wherever the libFuzzer runtime does), and a compile-only build of the CUDA
backtester. Like the fuzzer, the CUDA targets appear wherever their
toolchain does and are skipped without comment elsewhere.

## Replaying a day

Nasdaq publishes full-day ITCH 5.0 captures at
[emi.nasdaq.com/ITCH](https://emi.nasdaq.com/ITCH/Nasdaq%20ITCH/) — several
gigabytes each, gzipped. Put one under `data/` (gitignored) and run:

```sh
./build/release/itch_replay data/07302019.NASDAQ_ITCH50
```

The replay is also the correctness check. Every execute, cancel, delete,
and replace must name an order we currently hold, and no add may reuse a
live id; the exchange only sends those messages for orders on its book, so
a single miss means ours has diverged. The tool exits non-zero on any miss,
any unparsed message, or a capture that is not a whole day. On the
2019-07-30 file:

```
file
  bytes               8,661,679,413
  messages            282,229,684
  unparsed            0
  stocks              8,849
  system events       6
applied to the book
  adds                125,460,750
  executions          7,717,995
  cancels             2,358,032
  deletes             119,999,061
  replaces            21,253,951
rejected
  duplicate adds      0
  unknown executions  0
  unknown cancels     0
  unknown deletes     0
  unknown replaces    0
end of file
  orders still live   0
speed
  ...                    (see the table below)
OK: every event found its order
```

Every event found its order across the whole day, and the book drained to
zero at the close. CI replays a small generated capture
(`tests/data/sample.itch50`, rebuilt by `make_sample.py`) through the same
path on every push.

## Speed

Measured by `itch_replay` itself over the full 2019-07-30 day (release
preset, Apple-silicon laptop, best of three):

| order map | price levels | ns / message | day replayed in |
|---|---|---|---|
| `std::unordered_map` | `std::map` | 310 | 88 s |
| open addressing | `std::map` | 158 | 45 s |
| open addressing | sorted vectors | **115** | **33 s** |

The two container passes are `order_map.hpp` and the `Levels` comment in
`order_book.hpp`; each explains what it replaced and why the shape of the
workload made the replacement win. The measurement includes the kernel
paging the 8.1 GB file in.

## Backtesting on the GPU

A single backtest — one stock's day under one parameter set — is a
sequential state machine; no GPU can help it. What a GPU is genuinely for
is that research runs *sweeps*: here, 8,841 stocks × 470 parameter sets =
4,155,270 independent backtests, each its own GPU thread.

```
bar file ──┬── backtest      every (stock, parameters) pair on a thread pool
           └── backtest_gpu  the same sweep, one CUDA thread per pair
```

The pipeline: `itch_bars` replays a capture through the book and samples
every stock's BBO each second into a 3.1 GB memory-mapped bar file (the
slow part happens once). The strategy is mean reversion against an EMA —
chosen for its shape as much as its economics: state is 32 bytes (an EMA
needs one number where a windowed mean needs a window), so a backtest
lives in registers; arithmetic is all integer, so CPU and GPU results can
be compared *bit for bit* instead of "close enough"; and fills cross the
real spread from the real book, the cost toy backtests forget. One
`strategy_step` function, marked `__host__ __device__`, is the single
definition both backtesters run.

The kernel's shape follows the data: one block per stock, threads striding
the parameter sets. Every thread of a warp reads the *same* bar at the
same time step, which the hardware turns into one broadcast load — that
access pattern is why the bar file is stock-major with whole 16-byte bars,
not per-field columns.

Measured on a Modal T4 (`gpu/modal_run.py`), full day, full grid:

| where | time | strategy-bars/s |
|---|---|---|
| laptop CPU (Apple silicon), 1 thread | 296.0 s | 328 M |
| laptop CPU, all cores | 39.6 s | 2,456 M |
| T4 host's CPU, all cores | 85.3 s | 1,139 M |
| T4, kernel | 2.8 s | 34,491 M |
| **T4, end to end** | **3.5 s** | **27,571 M** |

All 4,155,270 results are bit-identical to the CPU's
(`backtest_gpu --check` verifies every one; the same differential runs as
a unit test wherever a GPU is present).

The optimization story is in the measurements, not the folklore. The v1
kernel already served bars above DRAM-equivalent rates — the warp
broadcast working — so the planned shared-memory staging would have been
decoration, and was dropped. The actual bottleneck was the PCIe bus: a
4.6 s upload in front of a 2.9 s kernel. The fix was overlap: the day
ping-pongs through two device buffers, the copy engine filling chunk k+1
while the kernel backtests chunk k, taking end-to-end from 7.5 s to 3.5 s
— the larger of the two times instead of their sum. Pinning the bars for
DMA is attempted too, but the driver refused the file-backed pages on the
T4 box, so the win is the overlap, and the tool reports which you got.

To reproduce: `pip install modal`, then

```sh
modal volume create itch-data
modal volume put itch-data data/07302019.bars /07302019.bars
modal run gpu/modal_run.py --check
```
