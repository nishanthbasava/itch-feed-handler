#include "itchbook/order_book.hpp"

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <optional>
#include <random>
#include <type_traits>
#include <vector>

using namespace itchbook;

namespace {

static_assert(sizeof(Order) == 12);  // 4+4+2+1, +1 tail padding
static_assert(std::is_trivially_copyable_v<Order>);

// Prices in these tests are written in ITCH fixed point: 100'0000 is $100.
constexpr Price kP99 = 99'0000;
constexpr Price kP100 = 100'0000;
constexpr Price kP101 = 101'0000;
constexpr Price kP102 = 102'0000;

std::vector<Level> levels(const OrderBook& book, Side side, std::size_t max = 100) {
  std::vector<Level> out;
  book.for_each_level(side, max, [&](const Level& l) { out.push_back(l); });
  return out;
}

Order buy(Price price, Quantity shares, StockLocate locate = 1) {
  return Order{price, shares, locate, Side::Buy};
}

Order sell(Price price, Quantity shares, StockLocate locate = 1) {
  return Order{price, shares, locate, Side::Sell};
}

}  // namespace

// ---- OrderBook: one stock's price levels ----

TEST(OrderBook, EmptyBookHasNoBestPrices) {
  OrderBook book;
  EXPECT_EQ(book.best_bid(), std::nullopt);
  EXPECT_EQ(book.best_ask(), std::nullopt);
  EXPECT_EQ(book.level_count(Side::Buy), 0u);
  EXPECT_EQ(book.level_count(Side::Sell), 0u);
}

TEST(OrderBook, BestBidIsTheHighestBuyPrice) {
  OrderBook book;
  book.add(Side::Buy, kP100, 10);
  book.add(Side::Buy, kP101, 20);
  book.add(Side::Buy, kP99, 30);
  EXPECT_EQ(book.best_bid(), (Level{kP101, 20, 1}));
  EXPECT_EQ(book.best_ask(), std::nullopt);  // sides are independent
}

TEST(OrderBook, BestAskIsTheLowestSellPrice) {
  OrderBook book;
  book.add(Side::Sell, kP101, 10);
  book.add(Side::Sell, kP100, 20);
  book.add(Side::Sell, kP102, 30);
  EXPECT_EQ(book.best_ask(), (Level{kP100, 20, 1}));
  EXPECT_EQ(book.best_bid(), std::nullopt);
}

TEST(OrderBook, OrdersAtTheSamePriceShareOneLevel) {
  OrderBook book;
  book.add(Side::Buy, kP100, 10);
  book.add(Side::Buy, kP100, 25);
  EXPECT_EQ(book.level_count(Side::Buy), 1u);
  EXPECT_EQ(book.best_bid(), (Level{kP100, 35, 2}));
}

TEST(OrderBook, ReduceLowersSharesButKeepsTheOrder) {
  OrderBook book;
  book.add(Side::Sell, kP100, 100);
  book.reduce(Side::Sell, kP100, 40);
  EXPECT_EQ(book.best_ask(), (Level{kP100, 60, 1}));
}

TEST(OrderBook, RemovingOneOfTwoOrdersKeepsTheLevel) {
  OrderBook book;
  book.add(Side::Buy, kP100, 10);
  book.add(Side::Buy, kP100, 25);
  book.remove(Side::Buy, kP100, 10);
  EXPECT_EQ(book.best_bid(), (Level{kP100, 25, 1}));
}

TEST(OrderBook, RemovingTheLastOrderErasesTheLevelAndExposesTheNextBest) {
  OrderBook book;
  book.add(Side::Buy, kP101, 10);
  book.add(Side::Buy, kP100, 20);
  book.remove(Side::Buy, kP101, 10);
  EXPECT_EQ(book.level_count(Side::Buy), 1u);
  EXPECT_EQ(book.best_bid(), (Level{kP100, 20, 1}));
}

TEST(OrderBook, DepthIsWalkedBestPriceFirstOnEachSide) {
  OrderBook book;
  for (Price p : {kP99, kP101, kP100}) book.add(Side::Buy, p, 1);
  for (Price p : {kP102, kP101, kP100}) book.add(Side::Sell, p, 2);

  EXPECT_EQ(levels(book, Side::Buy),
            (std::vector<Level>{{kP101, 1, 1}, {kP100, 1, 1}, {kP99, 1, 1}}));
  EXPECT_EQ(levels(book, Side::Sell),
            (std::vector<Level>{{kP100, 2, 1}, {kP101, 2, 1}, {kP102, 2, 1}}));
}

TEST(OrderBook, DepthStopsAtMaxLevels) {
  OrderBook book;
  for (Price p : {kP99, kP100, kP101}) book.add(Side::Buy, p, 1);
  EXPECT_EQ(levels(book, Side::Buy, 2), (std::vector<Level>{{kP101, 1, 1}, {kP100, 1, 1}}));
  EXPECT_TRUE(levels(book, Side::Buy, 0).empty());
}

TEST(OrderBook, LevelSharesDoNotOverflow32Bits) {
  OrderBook book;
  const Quantity big = std::numeric_limits<Quantity>::max();
  book.add(Side::Buy, kP100, big);
  book.add(Side::Buy, kP100, big);
  EXPECT_EQ(book.best_bid()->shares, 2 * std::uint64_t{big});
}

TEST(OrderBook, TakingFromAPriceWithNoLevelDoesNothing) {
  OrderBook book;
  book.add(Side::Buy, kP100, 10);
  book.reduce(Side::Buy, kP101, 5);
  book.remove(Side::Sell, kP100, 5);
  EXPECT_EQ(book.best_bid(), (Level{kP100, 10, 1}));
  EXPECT_EQ(book.best_ask(), std::nullopt);
}

// Random churn with std::map as the referee, comparing the full depth of
// both sides after every step. Prices land on a few dozen levels so the
// same level is created, emptied, and re-created constantly — the test
// that breaks the sorted vector if its ordering or insertion point is
// wrong in any corner.
TEST(OrderBook, MatchesAReferenceBookThroughRandomChurn) {
  OrderBook book;
  struct Totals {
    std::uint64_t shares = 0;
    std::uint32_t orders = 0;
  };
  std::map<Price, Totals> ref_bids, ref_asks;
  std::mt19937 rng(20270102);

  for (int step = 0; step < 20'000; ++step) {
    const Side side = rng() % 2 == 0 ? Side::Buy : Side::Sell;
    std::map<Price, Totals>& ref = side == Side::Buy ? ref_bids : ref_asks;
    const Price price = 90'0000 + static_cast<Price>(rng() % 64) * 2500;
    const Quantity shares = 1 + static_cast<Quantity>(rng() % 500);

    if (rng() % 3 == 0) {
      book.add(side, price, shares);
      Totals& t = ref[price];
      t.shares += shares;
      ++t.orders;
    } else {
      // Sometimes more shares than the level holds, sometimes a price with
      // no level at all: both must match the reference's outcome too.
      const bool order_gone = rng() % 2 == 0;
      if (order_gone) {
        book.remove(side, price, shares);
      } else {
        book.reduce(side, price, shares);
      }
      const auto it = ref.find(price);
      if (it != ref.end()) {
        Totals& t = it->second;
        t.shares -= shares < t.shares ? shares : t.shares;
        if (order_gone && t.orders > 0) --t.orders;
        if (t.orders == 0 || t.shares == 0) ref.erase(it);
      }
    }

    std::vector<Level> want_bids, want_asks;
    for (auto it = ref_bids.rbegin(); it != ref_bids.rend(); ++it) {
      want_bids.push_back(Level{it->first, it->second.shares, it->second.orders});
    }
    for (const auto& [p, t] : ref_asks) {
      want_asks.push_back(Level{p, t.shares, t.orders});
    }
    ASSERT_EQ(levels(book, Side::Buy), want_bids) << "step " << step;
    ASSERT_EQ(levels(book, Side::Sell), want_asks) << "step " << step;
  }
}

// ---- Market: live orders by id, one book per stock ----

TEST(Market, AddMakesTheOrderFindableAndPutsItOnItsBook) {
  Market market;
  EXPECT_TRUE(market.add(7, buy(kP100, 50)));

  const Order* o = market.find(7);
  ASSERT_NE(o, nullptr);
  EXPECT_EQ(o->price, kP100);
  EXPECT_EQ(o->shares, 50u);
  EXPECT_EQ(o->locate, 1);
  EXPECT_EQ(o->side, Side::Buy);

  EXPECT_EQ(market.order_count(), 1u);
  EXPECT_EQ(market.book(1).best_bid(), (Level{kP100, 50, 1}));
}

TEST(Market, AddingALiveIdAgainIsRejectedAndChangesNothing) {
  Market market;
  ASSERT_TRUE(market.add(7, buy(kP100, 50)));
  EXPECT_FALSE(market.add(7, sell(kP101, 99)));

  EXPECT_EQ(market.order_count(), 1u);
  EXPECT_EQ(market.find(7)->shares, 50u);
  EXPECT_EQ(market.book(1).best_bid(), (Level{kP100, 50, 1}));
  EXPECT_EQ(market.book(1).best_ask(), std::nullopt);
}

TEST(Market, PartialReduceKeepsTheOrderWithFewerShares) {
  Market market;
  market.add(7, sell(kP101, 100));
  EXPECT_TRUE(market.reduce(7, 30));

  ASSERT_NE(market.find(7), nullptr);
  EXPECT_EQ(market.find(7)->shares, 70u);
  EXPECT_EQ(market.book(1).best_ask(), (Level{kP101, 70, 1}));
}

TEST(Market, ReducingByEverythingRemovesTheOrder) {
  Market market;
  market.add(7, sell(kP101, 100));
  EXPECT_TRUE(market.reduce(7, 100));

  EXPECT_EQ(market.find(7), nullptr);
  EXPECT_EQ(market.order_count(), 0u);
  EXPECT_EQ(market.book(1).best_ask(), std::nullopt);
}

TEST(Market, ReducingByMoreThanIsLeftRemovesOnlyWhatWasThere) {
  Market market;
  market.add(7, buy(kP100, 100));
  market.add(8, buy(kP100, 40));
  EXPECT_TRUE(market.reduce(7, 500));

  EXPECT_EQ(market.find(7), nullptr);
  EXPECT_EQ(market.book(1).best_bid(), (Level{kP100, 40, 1}));  // order 8 untouched
}

TEST(Market, RemoveTakesTheWholeOrderOffTheBook) {
  Market market;
  market.add(7, buy(kP101, 100));
  market.add(8, buy(kP100, 40));
  market.reduce(7, 25);
  EXPECT_TRUE(market.remove(7));  // must take the remaining 75, not the original 100

  EXPECT_EQ(market.find(7), nullptr);
  EXPECT_EQ(market.book(1).best_bid(), (Level{kP100, 40, 1}));
}

TEST(Market, UnknownIdsAreReportedNotApplied) {
  Market market;
  market.add(7, buy(kP100, 100));
  EXPECT_FALSE(market.reduce(999, 10));
  EXPECT_FALSE(market.remove(999));
  EXPECT_EQ(market.find(999), nullptr);
  EXPECT_EQ(market.book(1).best_bid(), (Level{kP100, 100, 1}));
}

TEST(Market, ARemovedIdCanNoLongerBeReducedOrRemoved) {
  Market market;
  market.add(7, buy(kP100, 100));
  ASSERT_TRUE(market.remove(7));
  EXPECT_FALSE(market.remove(7));
  EXPECT_FALSE(market.reduce(7, 1));
}

TEST(Market, StocksHaveSeparateBooks) {
  Market market;
  market.add(1, buy(kP100, 10, 3));
  market.add(2, sell(kP101, 20, 3));
  market.add(3, buy(kP99, 30, 500));

  EXPECT_EQ(market.book(3).best_bid(), (Level{kP100, 10, 1}));
  EXPECT_EQ(market.book(3).best_ask(), (Level{kP101, 20, 1}));
  EXPECT_EQ(market.book(500).best_bid(), (Level{kP99, 30, 1}));
  EXPECT_EQ(market.book(500).best_ask(), std::nullopt);
}

TEST(Market, AStockWithNoOrdersHasAnEmptyBook) {
  Market market;
  market.add(1, buy(kP100, 10, 3));
  EXPECT_EQ(market.book(2).best_bid(), std::nullopt);       // below the highest locate seen
  EXPECT_EQ(market.book(60'000).best_bid(), std::nullopt);  // above it
}
