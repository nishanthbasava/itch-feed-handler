#include "itchbook/strategy.hpp"

#include <gtest/gtest.h>

#include <cstdint>
#include <type_traits>
#include <vector>

using namespace itchbook;

static_assert(sizeof(StrategyState) == 32);  // 8+8+4+4+4+4: fits in registers
static_assert(sizeof(StrategyParams) == 12);
static_assert(std::is_trivially_copyable_v<StrategyState>);
static_assert(std::is_trivially_copyable_v<StrategyParams>);

namespace {

// A divisor so large the EMA is effectively frozen at the first mid, which
// makes the band arithmetic in these tests checkable by hand.
constexpr StrategyParams kFrozen{1'000'000, /*entry*/ 50, /*exit*/ 10};

Bar bar(Price bid, Price ask) { return Bar{bid, ask, 100, 100}; }

StrategyState run(const StrategyParams& p, const std::vector<Bar>& bars) {
  StrategyState s;
  for (const Bar& b : bars) strategy_step(p, b, s);
  return s;
}

}  // namespace

TEST(Strategy, TheFirstTwoSidedBarOnlyWarmsUp) {
  const StrategyState s = run(kFrozen, {bar(990'0000, 990'0200)});  // far "below" nothing
  EXPECT_EQ(s.trades, 0u);
  EXPECT_GE(s.ema, 0);  // warmed up
}

TEST(Strategy, OneSidedBarsChangeNothing) {
  StrategyState s = run(kFrozen, {bar(100'0000, 100'0100)});
  const StrategyState before = s;
  strategy_step(kFrozen, Bar{99'0000, 0, 100, 0}, s);  // bid only
  strategy_step(kFrozen, Bar{0, 0, 0, 0}, s);          // empty
  EXPECT_EQ(s.cash, before.cash);
  EXPECT_EQ(s.trades, before.trades);
  EXPECT_EQ(s.last_bid, before.last_bid);  // a one-sided touch is not a touch
}

// Hand-checked round trip. EMA frozen at $100.00; the mid drops 99 cents
// below it (past the 50-cent entry band), so we buy 100 at the ask,
// 99.0200. It reverts to 9 cents below (inside the 10-cent exit band), so
// we sell 100 at the bid, 99.9000. P&L: (99.9000 - 99.0200) * 100 shares
// = $88, which is 880,000 in 1e-4 dollar units.
TEST(Strategy, BuysTheDipAndSellsTheReversion) {
  const StrategyState s = run(kFrozen, {
                                           bar(99'9900, 100'0100),  // warm up: mid $100
                                           bar(99'0000, 99'0200),   // dip: buy at the ask
                                           bar(99'9000, 99'9200),   // revert: sell at the bid
                                       });
  EXPECT_EQ(s.position, 0);
  EXPECT_EQ(s.trades, 2u);
  EXPECT_EQ(s.cash, 880'000);
}

// The mirror image: mid 99 cents above the EMA sells at the bid, reversion
// buys back at the ask. Same $88 by symmetry.
TEST(Strategy, SellsTheRipAndBuysTheReversion) {
  const StrategyState s = run(kFrozen, {
                                           bar(99'9900, 100'0100),   // warm up: mid $100
                                           bar(100'9800, 101'0000),  // rip: sell at the bid
                                           bar(100'0800, 100'1000),  // revert: buy at the ask
                                       });
  EXPECT_EQ(s.position, 0);
  EXPECT_EQ(s.trades, 2u);
  EXPECT_EQ(s.cash, 880'000);
}

// With both bands at zero the strategy enters and exits on consecutive
// flat bars, and the "profit" is exactly the spread it crossed twice:
// buy 100 at 100.0100, sell 100 at 99.9900, minus two cents a share.
TEST(Strategy, ARoundTripPaysTheSpread) {
  const StrategyParams zero_bands{1'000'000, 0, 0};
  const Bar flat = bar(99'9900, 100'0100);
  const StrategyState s = run(zero_bands, {flat, flat, flat});
  EXPECT_EQ(s.position, 0);
  EXPECT_EQ(s.trades, 2u);
  EXPECT_EQ(s.cash, -200 * 100);  // two cents * 100 shares, in 1e-4 dollars
}

TEST(Strategy, StaysInThePositionUntilTheExitBand) {
  const StrategyState s = run(kFrozen, {
                                           bar(99'9900, 100'0100),  // warm up
                                           bar(99'0000, 99'0200),   // enter long
                                           bar(98'0000, 98'0200),   // deeper: no pyramiding
                                           bar(99'0000, 99'0200),   // still below exit band
                                       });
  EXPECT_EQ(s.position, kTradeShares);
  EXPECT_EQ(s.trades, 1u);
}

TEST(Strategy, TheCloseFlattensAtTheLastRealTouch) {
  StrategyState s = run(kFrozen, {
                                     bar(99'9900, 100'0100),  // warm up
                                     bar(99'0000, 99'0200),   // enter long at 99.0200
                                 });
  ASSERT_EQ(s.position, kTradeShares);
  strategy_close(s);
  EXPECT_EQ(s.position, 0);
  EXPECT_EQ(s.trades, 2u);
  // Sold at the last bid, 99.0000: the round trip cost the 2-cent spread.
  EXPECT_EQ(s.cash, -200 * 100);
}

TEST(Strategy, TheCloseOfAFlatBookDoesNothing) {
  StrategyState s = run(kFrozen, {bar(99'9900, 100'0100)});
  strategy_close(s);
  EXPECT_EQ(s.trades, 0u);
  EXPECT_EQ(s.cash, 0);
}

// Pins the EMA's integer arithmetic exactly: with divisor 2, a 2-tick move
// drags the EMA 1 tick (in Q16, truncated toward zero like C++ division).
TEST(Strategy, TheEmaFollowsAtTheDivisorsSpeed) {
  const StrategyParams p{2, 50, 10};
  StrategyState s;
  strategy_step(p, bar(99'9900, 100'0100), s);  // ema = $100.0000 in Q16
  strategy_step(p, bar(99'9902, 100'0102), s);  // mid 2 units higher
  EXPECT_EQ(s.ema, (PriceQ{100'0001} << 16));
}
