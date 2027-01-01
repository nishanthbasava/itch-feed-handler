// Backtests the strategy over a day of bars, across the whole parameter
// grid, on every stock at once.
//
//   backtest data/07302019.bars [threads]
//
// Prints the sweep's size and speed, then the best parameter sets found.
// The speed line is the number the CUDA backtester has to beat, measured
// the same way it will be.
//
// Exit status: 0 on success, 2 if the bar file could not be read.
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <iomanip>
#include <iostream>
#include <numeric>
#include <span>
#include <string>
#include <vector>

#include "itchbook/bars_file.hpp"
#include "itchbook/sweep.hpp"

namespace {

std::string with_commas(std::uint64_t n) {
  std::string s = std::to_string(n);
  for (std::size_t i = s.size(); i > 3; i -= 3) s.insert(i - 3, ",");
  return s;
}

std::string dollars(std::int64_t pnl_units) {
  const std::int64_t cents = pnl_units / 100;  // 1e-4 dollars -> cents
  std::string s = (cents < 0 ? "-$" : "$") + with_commas(std::uint64_t(std::abs(cents) / 100));
  s += '.';
  s += static_cast<char>('0' + std::abs(cents) % 100 / 10);
  s += static_cast<char>('0' + std::abs(cents) % 10);
  return s;
}

// The default grid: 470 parameter sets from fast-and-tight to slow-and-wide.
itchbook::SweepGrid default_grid() {
  return {
      {2, 4, 8, 16, 32, 64, 128, 256, 512, 1024},  // EMA divisors
      {5, 10, 15, 20, 30, 40, 50, 75, 100},        // entry, cents from the EMA
      {0, 1, 2, 5, 10, 20},                        // exit, cents from the EMA
  };
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 2 || argc > 3) {
    std::cerr << "usage: " << argv[0] << " <bar file> [threads]\n";
    return 2;
  }

  try {
    const itchbook::BarsFile file(argv[1]);
    const unsigned threads = argc == 3 ? unsigned(std::stoul(argv[2])) : 0;

    std::vector<std::span<const itchbook::Bar>> stocks(file.stock_count());
    for (std::uint32_t i = 0; i < file.stock_count(); ++i) stocks[i] = file.bars(i);
    const std::vector<itchbook::StrategyParams> params = itchbook::expand(default_grid());

    const auto start = std::chrono::steady_clock::now();
    const std::vector<itchbook::SweepResult> results =
        itchbook::run_sweep(stocks, params, threads);
    const double seconds =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();

    const std::uint64_t backtests = std::uint64_t{file.stock_count()} * params.size();
    const std::uint64_t strategy_bars = backtests * file.bars_per_stock();
    std::cout << with_commas(backtests) << " backtests (" << with_commas(file.stock_count())
              << " stocks x " << with_commas(params.size()) << " parameter sets) of "
              << with_commas(file.bars_per_stock()) << " bars each\n"
              << std::fixed << std::setprecision(1) << seconds << " s, "
              << with_commas(std::uint64_t(double(strategy_bars) / seconds / 1e6))
              << " M strategy-bars/s\n\n";

    // The ten best backtests of the day. A research tool would aggregate a
    // parameter set across stocks; the replay here is about the engine, so
    // the report stays raw.
    std::vector<std::size_t> order(results.size());
    std::iota(order.begin(), order.end(), 0);
    const std::size_t top = std::min<std::size_t>(10, order.size());
    std::partial_sort(order.begin(), order.begin() + std::ptrdiff_t(top), order.end(),
                      [&](std::size_t a, std::size_t b) { return results[a].pnl > results[b].pnl; });

    std::cout << "ticker    divisor  entry  exit  trades         P&L\n";
    for (std::size_t i = 0; i < top; ++i) {
      const std::size_t stock = order[i] / params.size();
      const itchbook::StrategyParams& p = params[order[i] % params.size()];
      const itchbook::SweepResult& r = results[order[i]];
      std::cout << std::left << std::setw(10) << file.ticker(std::uint32_t(stock)) << std::right
                << std::setw(7) << p.ema_divisor << std::setw(7) << p.entry_ticks << std::setw(6)
                << p.exit_ticks << std::setw(8) << r.trades << std::setw(12) << dollars(r.pnl)
                << '\n';
    }
    return EXIT_SUCCESS;
  } catch (const std::exception& e) {
    std::cerr << "error: " << e.what() << '\n';
    return 2;
  }
}
