// The GPU backtester, and the proof it agrees with the CPU one.
//
//   backtest_gpu data/07302019.bars           run the sweep on the GPU
//   backtest_gpu data/07302019.bars --check   also run it on the CPU and
//                                             compare every result
//
// --check is the real test of the kernel: four million backtests, bit for
// bit. The comparison can be that strict because the strategy is integer
// arithmetic shared by both sides, not floating point re-derived twice.
//
// Exit status: 0 on success (and, with --check, agreement), 1 on any
// mismatch, 2 if the bar file could not be read.
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <iomanip>
#include <iostream>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "itchbook/bars_file.hpp"
#include "itchbook/sweep.hpp"
#include "sweep_cuda.hpp"

namespace {

std::string with_commas(std::uint64_t n) {
  std::string s = std::to_string(n);
  for (std::size_t i = s.size(); i > 3; i -= 3) s.insert(i - 3, ",");
  return s;
}

// The same grid the CPU tool uses, so the speed lines are comparable.
itchbook::SweepGrid default_grid() {
  return {
      {2, 4, 8, 16, 32, 64, 128, 256, 512, 1024},
      {5, 10, 15, 20, 30, 40, 50, 75, 100},
      {0, 1, 2, 5, 10, 20},
  };
}

double bars_per_second(std::uint64_t strategy_bars, double seconds) {
  return static_cast<double>(strategy_bars) / seconds;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 2 || argc > 3 || (argc == 3 && std::string_view(argv[2]) != "--check")) {
    std::cerr << "usage: " << argv[0] << " <bar file> [--check]\n";
    return 2;
  }
  const bool check = argc == 3;

  try {
    const itchbook::BarsFile file(argv[1]);
    const std::vector<itchbook::StrategyParams> params = itchbook::expand(default_grid());
    const std::uint64_t strategy_bars =
        std::uint64_t{file.stock_count()} * params.size() * file.bars_per_stock();

    // The file is stock-major and uniform, so stock 0's data() is the base
    // of every stock's series.
    const itchbook::GpuSweepReport gpu = itchbook::run_sweep_cuda(
        file.bars(0).data(), file.stock_count(), file.bars_per_stock(), params);

    std::cout << with_commas(std::uint64_t{file.stock_count()} * params.size())
              << " backtests of " << with_commas(file.bars_per_stock()) << " bars each\n"
              << std::fixed << std::setprecision(3)  //
              << "pin       " << gpu.pin_s << " s"
              << (gpu.pinned ? "" : "  (pinning refused; copies are pageable)") << '\n'
              << "upload    " << gpu.upload_s << " s busy, overlapped\n"
              << "kernel    " << gpu.kernel_s << " s busy, overlapped  ("
              << with_commas(std::uint64_t(bars_per_second(strategy_bars, gpu.kernel_s) / 1e6))
              << " M strategy-bars/s)\n"
              << "download  " << gpu.download_s << " s\n"
              << "total     " << gpu.total_s << " s end to end  ("
              << with_commas(std::uint64_t(bars_per_second(strategy_bars, gpu.total_s) / 1e6))
              << " M strategy-bars/s)\n";

    if (!check) return EXIT_SUCCESS;

    std::vector<std::span<const itchbook::Bar>> stocks(file.stock_count());
    for (std::uint32_t i = 0; i < file.stock_count(); ++i) stocks[i] = file.bars(i);

    const auto start = std::chrono::steady_clock::now();
    const std::vector<itchbook::SweepResult> cpu = itchbook::run_sweep(stocks, params);
    const double cpu_s =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    std::cout << "cpu       " << cpu_s << " s  ("
              << with_commas(std::uint64_t(bars_per_second(strategy_bars, cpu_s) / 1e6))
              << " M strategy-bars/s, all cores)\n"
              << "speedup   " << std::setprecision(1) << cpu_s / gpu.total_s
              << "x end to end, " << cpu_s / gpu.kernel_s << "x over the kernel alone\n";

    std::uint64_t mismatches = 0;
    for (std::size_t i = 0; i < cpu.size(); ++i) {
      if (!(cpu[i] == gpu.results[i])) {
        if (mismatches == 0) {
          std::cout << "MISMATCH at slot " << i << ": cpu pnl " << cpu[i].pnl << " trades "
                    << cpu[i].trades << ", gpu pnl " << gpu.results[i].pnl << " trades "
                    << gpu.results[i].trades << '\n';
        }
        ++mismatches;
      }
    }
    if (mismatches != 0) {
      std::cout << "FAIL: " << with_commas(mismatches) << " of " << with_commas(cpu.size())
                << " backtests disagree\n";
      return EXIT_FAILURE;
    }
    std::cout << "OK: " << with_commas(cpu.size()) << " backtests, bit-identical\n";
    return EXIT_SUCCESS;
  } catch (const std::exception& e) {
    std::cerr << "error: " << e.what() << '\n';
    return 2;
  }
}
