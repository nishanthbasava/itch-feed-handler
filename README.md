# itch-feed-handler

[![CI](https://github.com/nishanthbasava/itch-feed-handler/actions/workflows/ci.yml/badge.svg)](https://github.com/nishanthbasava/itch-feed-handler/actions/workflows/ci.yml)

A Nasdaq TotalView-ITCH 5.0 feed handler in C++20: it decodes the exchange's
binary market-data protocol and maintains the limit order book of every
stock, fast enough to replay a full trading day — 282 million messages —
in about half a minute.

The library is header-only, under `include/itchbook/`. There is no
framework and no dependency beyond the standard library; GoogleTest is
fetched for the tests only.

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

## Build and test

CMake presets drive everything (CMake ≥ 3.25):

```sh
cmake --workflow --preset release   # optimized; use for all measurements
cmake --workflow --preset debug     # ASan + UBSan
cmake --workflow --preset tsan      # ThreadSanitizer
```

Each workflow configures, builds, and runs the test suite. CI runs all
three on Linux GCC, the debug preset on Apple Clang, and a libFuzzer burst
over the parser on Linux Clang (`fuzz/feed_fuzzer.cpp` — the target exists
wherever the libFuzzer runtime does).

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
