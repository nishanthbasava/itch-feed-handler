#include "itchbook/bars.hpp"

#include <gtest/gtest.h>

#include <cstdint>
#include <optional>
#include <type_traits>

using namespace itchbook;

static_assert(sizeof(Bar) == 16);  // 4+4+4+4: four bars per cache line
static_assert(std::is_trivially_copyable_v<Bar>);

namespace {

// A session of ten 1-second bars starting at t=100s, so the arithmetic in
// the tests is readable.
constexpr Timestamp kSec = 1'000'000'000;
constexpr Timestamp kStart = 100 * kSec;
constexpr Timestamp kEnd = 110 * kSec;

Bbo quote(Timestamp t, StockLocate locate, Price bid, Price ask) {
  Bbo b{t, locate, std::nullopt, std::nullopt};
  if (bid != 0) b.bid = Level{bid, 100, 1};
  if (ask != 0) b.ask = Level{ask, 200, 2};
  return b;
}

}  // namespace

TEST(BarSampler, HoldsTheLastQuoteAcrossQuietBars) {
  BarSampler s(kStart, kEnd, kSec);
  s.on_bbo(quote(kStart + kSec / 2, 1, 1000, 1010));  // during bar 0
  s.on_bbo(quote(kStart + 4 * kSec, 1, 1002, 1012));  // at the open of bar 4
  s.finish();

  const auto& bars = s.series(1);
  ASSERT_EQ(bars.size(), 10u);
  for (int i = 0; i < 4; ++i) {
    EXPECT_EQ(bars[i], (Bar{1000, 1010, 100, 200})) << "bar " << i;
  }
  for (int i = 4; i < 10; ++i) {
    EXPECT_EQ(bars[i], (Bar{1002, 1012, 100, 200})) << "bar " << i;
  }
}

TEST(BarSampler, PreSessionQuotesSetTheFirstBar) {
  BarSampler s(kStart, kEnd, kSec);
  s.on_bbo(quote(kStart - 50 * kSec, 1, 1000, 1010));
  s.finish();

  EXPECT_EQ(s.series(1).front(), (Bar{1000, 1010, 100, 200}));
}

// A change at exactly a bar's close belongs to the next bar: the close is
// the end of the old interval, not the start of it.
TEST(BarSampler, AChangeAtTheCloseSettlesTheOldBarFirst) {
  BarSampler s(kStart, kEnd, kSec);
  s.on_bbo(quote(kStart, 1, 1000, 1010));
  s.on_bbo(quote(kStart + kSec, 1, 2000, 2010));  // exactly bar 0's close
  s.finish();

  EXPECT_EQ(s.series(1)[0].bid_price, 1000u);
  EXPECT_EQ(s.series(1)[1].bid_price, 2000u);
}

TEST(BarSampler, ChangesAfterTheSessionChangeNothing) {
  BarSampler s(kStart, kEnd, kSec);
  s.on_bbo(quote(kStart, 1, 1000, 1010));
  s.on_bbo(quote(kEnd + kSec, 1, 9999, 9999));
  s.finish();

  ASSERT_EQ(s.series(1).size(), 10u);  // not one bar more
  EXPECT_EQ(s.series(1).back().bid_price, 1000u);
}

TEST(BarSampler, AOneSidedQuoteLeavesTheOtherSideZero) {
  BarSampler s(kStart, kEnd, kSec);
  s.on_bbo(quote(kStart, 1, 1000, 0));  // bid only
  s.finish();

  EXPECT_EQ(s.series(1).front(), (Bar{1000, 0, 100, 0}));
}

TEST(BarSampler, BarsBeforeTheFirstQuoteAreEmpty) {
  BarSampler s(kStart, kEnd, kSec);
  s.on_bbo(quote(kStart + 5 * kSec, 1, 1000, 1010));
  s.finish();

  EXPECT_EQ(s.series(1)[4], (Bar{0, 0, 0, 0}));
  EXPECT_EQ(s.series(1)[5], (Bar{1000, 1010, 100, 200}));
}

TEST(BarSampler, AStockThatNeverQuotedHasNoSeries) {
  BarSampler s(kStart, kEnd, kSec);
  s.on_bbo(quote(kStart, 7, 1000, 1010));
  s.finish();

  EXPECT_TRUE(s.series(1).empty());
  EXPECT_TRUE(s.series(999).empty());  // past every locate seen
  EXPECT_EQ(s.series(7).size(), 10u);
}

TEST(BarSampler, StocksAreSampledIndependently) {
  BarSampler s(kStart, kEnd, kSec);
  s.on_bbo(quote(kStart, 1, 1000, 1010));
  s.on_bbo(quote(kStart + 3 * kSec, 2, 5000, 5050));
  s.finish();

  EXPECT_EQ(s.series(1)[5].bid_price, 1000u);
  EXPECT_EQ(s.series(2)[2].bid_price, 0u);
  EXPECT_EQ(s.series(2)[5].bid_price, 5000u);
}
