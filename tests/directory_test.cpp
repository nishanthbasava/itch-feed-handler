#include "itchbook/directory.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <string_view>

using namespace itchbook;

namespace {

// A decoded 'R' event, the way the parser would hand it over: the ticker
// left-justified in the 8-byte field, padded with spaces.
StockDirectory entry(StockLocate locate, std::string_view ticker,
                     Quantity round_lot_size = 100) {
  StockDirectory e{};
  e.locate = locate;
  e.round_lot_size = round_lot_size;
  e.stock.fill(' ');
  std::copy(ticker.begin(), ticker.end(), e.stock.begin());
  return e;
}

}  // namespace

TEST(Directory, TickerLosesItsWirePadding) {
  Directory d;
  d.add(entry(7, "AAPL"));
  d.add(entry(8, "ZVZZT"));

  EXPECT_EQ(d.ticker(7), "AAPL");
  EXPECT_EQ(d.ticker(8), "ZVZZT");
  EXPECT_EQ(d.size(), 2u);
}

TEST(Directory, UnknownLocateHasNoEntry) {
  Directory d;
  d.add(entry(7, "AAPL"));

  EXPECT_EQ(d.ticker(6), "");   // inside the vector, never named
  EXPECT_EQ(d.ticker(99), "");  // past the end
  EXPECT_EQ(d.round_lot_size(6), 0u);
  EXPECT_EQ(d.round_lot_size(99), 0u);
}

TEST(Directory, LocateIsFoundByTicker) {
  Directory d;
  d.add(entry(7, "AAPL"));

  EXPECT_EQ(d.locate("AAPL"), 7);
  EXPECT_EQ(d.locate("MSFT"), std::nullopt);
  // The padded form is the wire's business, not the caller's.
  EXPECT_EQ(d.locate("AAPL    "), std::nullopt);
  // An unnamed locate must not be findable by its empty ticker.
  EXPECT_EQ(d.locate(""), std::nullopt);
}

TEST(Directory, ARepeatedEntryOverwritesAndCountsOnce) {
  Directory d;
  d.add(entry(7, "AAPL", 100));
  d.add(entry(7, "AAPL", 10));  // the exchange re-sends on a change

  EXPECT_EQ(d.round_lot_size(7), 10u);
  EXPECT_EQ(d.size(), 1u);
}

TEST(Directory, StartsEmpty) {
  const Directory d;
  EXPECT_EQ(d.size(), 0u);
  EXPECT_EQ(d.ticker(0), "");
  EXPECT_EQ(d.locate("AAPL"), std::nullopt);
}
