#include "itchbook/order_map.hpp"

#include <gtest/gtest.h>

#include <cstdint>
#include <random>
#include <unordered_map>
#include <vector>

using namespace itchbook;

static_assert(sizeof(Order) == 12);  // 4+4+2+1, +1 tail padding

namespace {

// An order whose fields encode n, so a lookup can prove it got the right
// order back and not just some order.
Order order_of(std::uint32_t n) {
  return Order{n, n + 1, static_cast<StockLocate>(n % 100),
               n % 2 == 0 ? Side::Buy : Side::Sell};
}

}  // namespace

TEST(OrderMap, InsertFindEraseRoundTrip) {
  OrderMap m;
  EXPECT_TRUE(m.insert(7, order_of(1)));
  ASSERT_NE(m.find(7), nullptr);
  EXPECT_EQ(m.find(7)->price, 1u);
  EXPECT_EQ(m.size(), 1u);

  m.erase(m.find(7));
  EXPECT_EQ(m.find(7), nullptr);
  EXPECT_EQ(m.size(), 0u);
}

TEST(OrderMap, MissingIdsAreNotFound) {
  OrderMap m;
  EXPECT_EQ(m.find(7), nullptr);
  m.insert(7, order_of(1));
  EXPECT_EQ(m.find(8), nullptr);
}

TEST(OrderMap, DuplicateInsertKeepsTheFirstOrder) {
  OrderMap m;
  EXPECT_TRUE(m.insert(7, order_of(1)));
  EXPECT_FALSE(m.insert(7, order_of(2)));
  EXPECT_EQ(m.find(7)->price, 1u);
  EXPECT_EQ(m.size(), 1u);
}

TEST(OrderMap, ZeroIsAnOrdinaryId) {
  OrderMap m;
  EXPECT_TRUE(m.insert(0, order_of(1)));
  ASSERT_NE(m.find(0), nullptr);
  m.erase(m.find(0));
  EXPECT_EQ(m.find(0), nullptr);
}

TEST(OrderMap, FoundOrdersCanBeChangedInPlace) {
  OrderMap m;
  m.insert(7, order_of(1));
  m.find(7)->shares = 42;
  EXPECT_EQ(m.find(7)->shares, 42u);
}

// Crosses several growths (the table starts at 1024 slots), then checks
// every order survived with its own fields.
TEST(OrderMap, GrowthKeepsEveryOrder) {
  OrderMap m;
  constexpr std::uint32_t kCount = 10'000;
  for (std::uint32_t n = 0; n < kCount; ++n) {
    ASSERT_TRUE(m.insert(n, order_of(n)));
  }
  EXPECT_EQ(m.size(), kCount);
  for (std::uint32_t n = 0; n < kCount; ++n) {
    ASSERT_NE(m.find(n), nullptr) << "id " << n;
    EXPECT_EQ(m.find(n)->price, n);
  }
}

// The test that earns the trust: a long random churn of inserts and erases,
// with std::unordered_map as the referee. Ids are drawn from a small range
// so slots are erased and re-filled constantly — the workload backward-shift
// deletion exists for, and the one that breaks it if its shift condition is
// wrong in any corner.
TEST(OrderMap, MatchesAReferenceMapThroughRandomChurn) {
  OrderMap m;
  std::unordered_map<OrderId, std::uint32_t> reference;
  std::mt19937 rng(20270101);
  std::uniform_int_distribution<OrderId> id_of(0, 4095);
  std::uint32_t stamp = 0;

  for (int step = 0; step < 200'000; ++step) {
    const OrderId id = id_of(rng);
    switch (rng() % 3) {
      case 0: {  // insert: both maps must agree on whether id was new
        const bool inserted = m.insert(id, order_of(stamp));
        EXPECT_EQ(inserted, reference.try_emplace(id, stamp).second);
        ++stamp;
        break;
      }
      case 1: {  // erase if present
        Order* found = m.find(id);
        const auto it = reference.find(id);
        ASSERT_EQ(found == nullptr, it == reference.end());
        if (found != nullptr) {
          m.erase(found);
          reference.erase(it);
        }
        break;
      }
      case 2: {  // find: presence and contents must match
        const Order* found = m.find(id);
        const auto it = reference.find(id);
        ASSERT_EQ(found == nullptr, it == reference.end());
        if (found != nullptr) {
          ASSERT_EQ(found->price, it->second);
        }
        break;
      }
    }
  }

  EXPECT_EQ(m.size(), reference.size());
  for (const auto& [id, price] : reference) {
    ASSERT_NE(m.find(id), nullptr) << "id " << id;
    EXPECT_EQ(m.find(id)->price, price);
  }
}
