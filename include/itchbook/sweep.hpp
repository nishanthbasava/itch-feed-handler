// Runs the strategy across every (stock, parameter set) pair of a sweep.
//
// One backtest — one stock's day under one parameter set — is a sequential
// state machine and cannot be split. A sweep is thousands of independent
// ones, which is where all the parallelism in this project comes from: here
// a thread pool claims a stock at a time; the CUDA version gives every
// (stock, parameter set) pair its own GPU thread. Both fill the same
// stock-major result layout, so comparing them is one memcmp.
//
// Every slot is written exactly once, by whichever thread claimed its
// stock, so the results are byte-identical whatever the thread count — the
// determinism the tests (and the GPU comparison) rely on.
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <span>
#include <thread>
#include <vector>

#include "itchbook/bars.hpp"
#include "itchbook/strategy.hpp"

namespace itchbook {

// One backtest's outcome. The (stock, parameter) pair is implicit in the
// slot index: results[stock * params.size() + param].
struct SweepResult {
  std::int64_t pnl;       // 1e-4 dollar units, position closed
  std::uint32_t trades;
  std::uint32_t pad = 0;  // explicit, so the struct is 16 bytes everywhere

  friend bool operator==(const SweepResult&, const SweepResult&) = default;
};

// One stock's day under one parameter set, start to forced close.
inline SweepResult run_one(std::span<const Bar> bars, const StrategyParams& p) {
  StrategyState s;
  for (const Bar& b : bars) strategy_step(p, b, s);
  strategy_close(s);
  return {s.cash, s.trades, 0};
}

// The whole sweep. `threads` of 0 means one per hardware core. Claiming a
// whole stock per pool round is coarse enough that the shared counter
// never contends and fine enough that thousands of stocks balance over
// any core count.
inline std::vector<SweepResult> run_sweep(std::span<const std::span<const Bar>> stocks,
                                          std::span<const StrategyParams> params,
                                          unsigned threads = 0) {
  if (threads == 0) threads = std::thread::hardware_concurrency() > 0
                                  ? std::thread::hardware_concurrency()
                                  : 1;
  std::vector<SweepResult> results(stocks.size() * params.size());

  std::atomic<std::size_t> next{0};
  const auto worker = [&] {
    while (true) {
      const std::size_t s = next.fetch_add(1, std::memory_order_relaxed);
      if (s >= stocks.size()) return;
      for (std::size_t p = 0; p < params.size(); ++p) {
        results[s * params.size() + p] = run_one(stocks[s], params[p]);
      }
    }
  };

  std::vector<std::thread> pool;
  for (unsigned i = 1; i < threads; ++i) pool.emplace_back(worker);
  worker();  // this thread is the pool's first member
  for (std::thread& t : pool) t.join();
  return results;
}

// The axes of a sweep. expand() takes their cross product, dropping the
// combinations the strategy's invariant forbids (entry must exceed exit),
// in a fixed order both backtesters and the tests can rely on.
struct SweepGrid {
  std::vector<std::int32_t> ema_divisors;
  std::vector<std::int32_t> entry_ticks;
  std::vector<std::int32_t> exit_ticks;
};

inline std::vector<StrategyParams> expand(const SweepGrid& g) {
  std::vector<StrategyParams> out;
  for (const std::int32_t d : g.ema_divisors) {
    for (const std::int32_t entry : g.entry_ticks) {
      for (const std::int32_t exit_ : g.exit_ticks) {
        if (exit_ < entry) out.push_back({d, entry, exit_});
      }
    }
  }
  return out;
}

}  // namespace itchbook
