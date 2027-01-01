#include "itchbook/sweep.hpp"

#include <gtest/gtest.h>

#include <cstdint>
#include <span>
#include <type_traits>
#include <vector>

using namespace itchbook;

static_assert(sizeof(SweepResult) == 16);
static_assert(std::is_trivially_copyable_v<SweepResult>);

namespace {

Bar bar(Price bid, Price ask) { return Bar{bid, ask, 100, 100}; }

// The hand-checked scenario from strategy_test: a dip bought at the ask,
// a reversion sold at the bid, worth exactly $88.
const std::vector<Bar> kDipAndRevert = {
    bar(99'9900, 100'0100),
    bar(99'0000, 99'0200),
    bar(99'9000, 99'9200),
};
constexpr StrategyParams kFrozen{1'000'000, 50, 10};

// Random-ish but deterministic bars, different per stock, so thread-count
// comparisons run over work that actually differs from slot to slot.
std::vector<Bar> wiggle(std::uint32_t seed, std::size_t n) {
  std::vector<Bar> bars;
  std::uint64_t x = seed * 2654435761u + 1;
  for (std::size_t i = 0; i < n; ++i) {
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    const Price bid = 90'0000 + static_cast<Price>(x % 20'0000);
    bars.push_back(bar(bid, bid + 100 + static_cast<Price>(x % 300)));
  }
  return bars;
}

}  // namespace

TEST(Sweep, ExpandTakesTheCrossProductAndDropsForbiddenPoints) {
  const std::vector<StrategyParams> params =
      expand({{2, 4}, {10, 20}, {5, 10, 20}});  // exit 10 invalid for entry 10, 20 for both

  // Per divisor: entry 10 pairs with exit 5; entry 20 with exits 5 and 10.
  ASSERT_EQ(params.size(), 6u);
  EXPECT_EQ(params[0], (StrategyParams{2, 10, 5}));
  EXPECT_EQ(params[1], (StrategyParams{2, 20, 5}));
  EXPECT_EQ(params[2], (StrategyParams{2, 20, 10}));
  EXPECT_EQ(params[3], (StrategyParams{4, 10, 5}));
}

TEST(Sweep, RunOneMatchesTheHandComputedScenario) {
  const SweepResult r = run_one(kDipAndRevert, kFrozen);
  EXPECT_EQ(r.pnl, 880'000);
  EXPECT_EQ(r.trades, 2u);
}

TEST(Sweep, ResultsAreStockMajor) {
  const std::vector<Bar> quiet = {bar(100'0000, 100'0200)};
  const std::vector<std::span<const Bar>> stocks = {kDipAndRevert, quiet};
  const std::vector<StrategyParams> params = {kFrozen, {1'000'000, 200, 0}};  // wide: never enters

  const std::vector<SweepResult> r = run_sweep(stocks, params, 1);
  ASSERT_EQ(r.size(), 4u);
  EXPECT_EQ(r[0].pnl, 880'000);  // stock 0, param 0
  EXPECT_EQ(r[1].pnl, 0);        // stock 0, param 1: band too wide to enter
  EXPECT_EQ(r[2].pnl, 0);        // stock 1 never moves
  EXPECT_EQ(r[3].pnl, 0);
  EXPECT_EQ(r[0].trades, 2u);
  EXPECT_EQ(r[1].trades, 0u);
}

// The determinism the GPU comparison will lean on: any thread count, same
// bytes. 37 stocks across 8 threads makes claim order genuinely race.
TEST(Sweep, EveryThreadCountProducesTheSameBytes) {
  std::vector<std::vector<Bar>> series;
  for (std::uint32_t s = 0; s < 37; ++s) series.push_back(wiggle(s, 500));
  std::vector<std::span<const Bar>> stocks(series.begin(), series.end());
  const std::vector<StrategyParams> params = expand({{2, 8, 64}, {5, 20, 50}, {0, 2, 10}});

  const std::vector<SweepResult> one = run_sweep(stocks, params, 1);
  const std::vector<SweepResult> eight = run_sweep(stocks, params, 8);
  EXPECT_EQ(one, eight);
}

TEST(Sweep, AnEmptySweepIsEmpty) {
  EXPECT_TRUE(run_sweep({}, std::vector<StrategyParams>{kFrozen}).empty());
  const std::vector<std::span<const Bar>> stocks = {kDipAndRevert};
  EXPECT_TRUE(run_sweep(stocks, {}).empty());
}
