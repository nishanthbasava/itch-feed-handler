// Built only when CUDA is enabled; runs only where a GPU is present.
// The differential test: the GPU sweep must reproduce the CPU sweep bit
// for bit over data wiggly enough to trade, across every parameter set.
#include "../cuda/sweep_cuda.hpp"

#include <gtest/gtest.h>

#include <cstdint>
#include <span>
#include <vector>

#include "itchbook/sweep.hpp"

using namespace itchbook;

namespace {

// Deterministic per-stock noise, uniform length: the bar file's shape.
std::vector<Bar> market(std::uint32_t stocks, std::uint32_t bars_per_stock) {
  std::vector<Bar> bars;
  for (std::uint32_t s = 0; s < stocks; ++s) {
    std::uint64_t x = (s + 1) * 2654435761u;
    for (std::uint32_t t = 0; t < bars_per_stock; ++t) {
      x ^= x << 13;
      x ^= x >> 7;
      x ^= x << 17;
      const Price bid = 90'0000 + static_cast<Price>(x % 20'0000);
      bars.push_back(Bar{bid, bid + 100 + static_cast<Price>(x % 300), 100, 100});
    }
  }
  return bars;
}

}  // namespace

TEST(SweepCuda, MatchesTheCpuSweepBitForBit) {
  constexpr std::uint32_t kStocks = 61;
  constexpr std::uint32_t kBars = 700;
  const std::vector<Bar> bars = market(kStocks, kBars);
  const std::vector<StrategyParams> params =
      expand({{2, 8, 64, 512}, {5, 10, 20, 50}, {0, 1, 5, 10}});

  std::vector<std::span<const Bar>> stocks(kStocks);
  for (std::uint32_t s = 0; s < kStocks; ++s) stocks[s] = {bars.data() + s * kBars, kBars};
  const std::vector<SweepResult> cpu = run_sweep(stocks, params);

  const GpuSweepReport gpu = run_sweep_cuda(bars.data(), kStocks, kBars, params);
  ASSERT_EQ(gpu.results.size(), cpu.size());
  for (std::size_t i = 0; i < cpu.size(); ++i) {
    ASSERT_EQ(cpu[i], gpu.results[i]) << "slot " << i;
  }
}

// A tiny chunk size forces many ping-pong rounds over a partial last
// chunk, so the overlap machinery itself is what this test exercises.
TEST(SweepCuda, ChunkedUploadsChangeNothing) {
  constexpr std::uint32_t kStocks = 61;
  constexpr std::uint32_t kBars = 700;
  const std::vector<Bar> bars = market(kStocks, kBars);
  const std::vector<StrategyParams> params = expand({{2, 64}, {5, 20}, {0, 5}});

  const GpuSweepReport whole = run_sweep_cuda(bars.data(), kStocks, kBars, params);
  const GpuSweepReport chunked =
      run_sweep_cuda(bars.data(), kStocks, kBars, params, /*chunk_stocks=*/16);
  EXPECT_EQ(whole.results, chunked.results);
}

TEST(SweepCuda, AnEmptySweepIsEmpty) {
  const std::vector<Bar> bars = market(1, 8);
  EXPECT_TRUE(run_sweep_cuda(bars.data(), 1, 8, {}).results.empty());
  EXPECT_TRUE(run_sweep_cuda(bars.data(), 0, 8, std::vector<StrategyParams>{{2, 5, 0}})
                  .results.empty());
}
