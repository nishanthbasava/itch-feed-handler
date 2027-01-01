#include "itchbook/bbo_tap.hpp"

#include <gtest/gtest.h>

#include <cstdint>
#include <optional>
#include <vector>

using namespace itchbook;

namespace {

constexpr Price kP99 = 99'0000;
constexpr Price kP100 = 100'0000;
constexpr Price kP101 = 101'0000;
constexpr Price kP102 = 102'0000;

struct Listener {
  std::vector<Bbo> updates;
  void on_bbo(const Bbo& b) { updates.push_back(b); }
};

// The tap is a parser handler, so the tests drive it with decoded events
// directly; the wire-to-event path has its own tests.
struct Tap {
  Listener listener;
  BboTap<Listener> tap{listener};

  Tap& add(OrderId id, Side side, Quantity shares, Price price, StockLocate locate = 1,
           Timestamp ts = 1) {
    tap.on_add(AddOrder{ts, id, price, shares, locate, side});
    return *this;
  }
  Tap& execute(OrderId id, Quantity shares, StockLocate locate = 1, Timestamp ts = 1) {
    tap.on_executed(OrderExecuted{ts, id, shares, locate});
    return *this;
  }
  Tap& cancel(OrderId id, Quantity shares) {
    tap.on_cancel(OrderCancel{1, id, shares, 1});
    return *this;
  }
  Tap& del(OrderId id) {
    tap.on_delete(OrderDelete{1, id, 1});
    return *this;
  }
  Tap& replace(OrderId old_id, OrderId new_id, Quantity shares, Price price,
               StockLocate header_locate = 1) {
    tap.on_replace(OrderReplace{1, old_id, new_id, price, shares, header_locate});
    return *this;
  }
  const std::vector<Bbo>& updates() const { return listener.updates; }
  const Bbo& last() const { return listener.updates.back(); }
};

}  // namespace

TEST(BboTap, TheFirstQuoteOnEachSidePublishes) {
  Tap t;
  t.add(1, Side::Buy, 100, kP100);
  ASSERT_EQ(t.updates().size(), 1u);
  EXPECT_EQ(t.last().bid, (Level{kP100, 100, 1}));
  EXPECT_EQ(t.last().ask, std::nullopt);

  t.add(2, Side::Sell, 50, kP101);
  ASSERT_EQ(t.updates().size(), 2u);
  EXPECT_EQ(t.last().bid, (Level{kP100, 100, 1}));
  EXPECT_EQ(t.last().ask, (Level{kP101, 50, 1}));
}

TEST(BboTap, OnlyTheBestPriceLevelsPublish) {
  Tap t;
  t.add(1, Side::Buy, 100, kP100).add(2, Side::Sell, 50, kP101);
  const std::size_t published = t.updates().size();

  t.add(3, Side::Buy, 10, kP99);  // deeper bid: top unchanged
  t.add(4, Side::Sell, 10, kP102);  // deeper ask: top unchanged
  t.execute(3, 5);  // trades at a deeper level: top unchanged
  EXPECT_EQ(t.updates().size(), published);
}

TEST(BboTap, SharesJoiningTheBestPublish) {
  Tap t;
  t.add(1, Side::Buy, 100, kP100);
  t.add(2, Side::Buy, 50, kP100);  // same price: shares and order count change

  ASSERT_EQ(t.updates().size(), 2u);
  EXPECT_EQ(t.last().bid, (Level{kP100, 150, 2}));
}

TEST(BboTap, EmptyingTheBestPublishesTheNextLevel) {
  Tap t;
  t.add(1, Side::Sell, 100, kP101).add(2, Side::Sell, 200, kP102);
  t.execute(1, 100);  // the whole best ask trades

  EXPECT_EQ(t.last().ask, (Level{kP102, 200, 1}));
}

TEST(BboTap, EmptyingTheLastLevelPublishesAnEmptySide) {
  Tap t;
  t.add(1, Side::Buy, 100, kP100);
  t.del(1);

  ASSERT_EQ(t.updates().size(), 2u);
  EXPECT_EQ(t.last().bid, std::nullopt);
}

TEST(BboTap, RejectedEventsPublishNothing) {
  Tap t;
  t.add(1, Side::Buy, 100, kP100);
  const std::size_t published = t.updates().size();

  t.execute(99, 10);  // unknown id: the builder rejects it
  t.del(98);
  EXPECT_EQ(t.updates().size(), published);
  EXPECT_EQ(t.tap.builder().stats().rejected(), 2u);
}

TEST(BboTap, AReplaceAcrossPricesPublishesTheNewTop) {
  Tap t;
  t.add(1, Side::Buy, 100, kP100);
  t.replace(1, 2, 100, kP101);

  EXPECT_EQ(t.last().bid, (Level{kP101, 100, 1}));
}

TEST(BboTap, UpdatesNameTheStockAndTheEventsTimestamp) {
  Tap t;
  t.add(1, Side::Buy, 100, kP100, 7, 1'000);
  t.add(2, Side::Buy, 10, kP99, 3, 2'000);  // another stock's first (and best) bid

  ASSERT_EQ(t.updates().size(), 2u);
  EXPECT_EQ(t.updates()[0].locate, 7);
  EXPECT_EQ(t.updates()[0].timestamp, 1'000u);
  EXPECT_EQ(t.updates()[1].locate, 3);
  EXPECT_EQ(t.updates()[1].timestamp, 2'000u);
}

// The builder applies a replace to the stock the old order rests on, not
// the stock the message header claims (see BookBuilder::on_replace). The
// tap must watch the same book, or it would diff one stock while the
// builder changes another.
TEST(BboTap, AReplaceFollowsTheRestingOrderNotTheHeader) {
  Tap t;
  t.add(1, Side::Sell, 100, kP102, 7);
  t.replace(1, 2, 100, kP101, /*header_locate=*/1);

  EXPECT_EQ(t.last().locate, 7);
  EXPECT_EQ(t.last().ask, (Level{kP101, 100, 1}));
}
