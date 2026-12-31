#include "itchbook/book_builder.hpp"

#include <gtest/gtest.h>

#include <cstdint>
#include <optional>
#include <string_view>
#include <vector>

#include "itchbook/file_reader.hpp"

using namespace itchbook;

namespace {

constexpr Price kP99 = 99'0000;
constexpr Price kP100 = 100'0000;
constexpr Price kP101 = 101'0000;
constexpr Price kP102 = 102'0000;

// Builds a capture file in memory, one framed message per call. The bytes
// are written by hand, not with the library's own helpers, so these tests
// exercise the whole path: framing -> parser -> builder -> book.
class Feed {
 public:
  Feed& system_event(char code) {
    start(12, 'S', 0);
    bytes_.push_back(static_cast<std::uint8_t>(code));
    return *this;
  }

  Feed& trading_action(std::uint16_t locate, char state) {
    start(25, 'H', locate);
    for (int i = 0; i < 8; ++i) bytes_.push_back(' ');  // stock symbol, unused
    bytes_.push_back(static_cast<std::uint8_t>(state));
    for (int i = 0; i < 5; ++i) bytes_.push_back(0);  // reserved, reason
    return *this;
  }

  Feed& directory(std::uint16_t locate, std::string_view ticker) {
    start(39, 'R', locate);
    for (std::size_t i = 0; i < 8; ++i) {
      bytes_.push_back(static_cast<std::uint8_t>(i < ticker.size() ? ticker[i] : ' '));
    }
    bytes_.push_back('Q');  // market category
    bytes_.push_back('N');  // financial status
    be(100, 4);             // round lot size
    for (int i = 0; i < 14; ++i) bytes_.push_back(0);  // the rest, unused
    return *this;
  }

  Feed& add(std::uint64_t id, char side, std::uint32_t shares, std::uint32_t price,
            std::uint16_t locate = 1) {
    start(36, 'A', locate);
    be(id, 8);
    bytes_.push_back(static_cast<std::uint8_t>(side));
    be(shares, 4);
    for (char c : {'T', 'E', 'S', 'T', ' ', ' ', ' ', ' '}) {
      bytes_.push_back(static_cast<std::uint8_t>(c));  // stock symbol, unused
    }
    be(price, 4);
    return *this;
  }

  Feed& execute(std::uint64_t id, std::uint32_t shares) {
    start(31, 'E', 1);
    be(id, 8);
    be(shares, 4);
    be(0, 8);  // match number
    return *this;
  }

  Feed& execute_at(std::uint64_t id, std::uint32_t shares, std::uint32_t price) {
    start(36, 'C', 1);
    be(id, 8);
    be(shares, 4);
    be(0, 8);  // match number
    bytes_.push_back('Y');  // printable
    be(price, 4);
    return *this;
  }

  Feed& cancel(std::uint64_t id, std::uint32_t shares) {
    start(23, 'X', 1);
    be(id, 8);
    be(shares, 4);
    return *this;
  }

  Feed& del(std::uint64_t id) {
    start(19, 'D', 1);
    be(id, 8);
    return *this;
  }

  Feed& replace(std::uint64_t old_id, std::uint64_t new_id, std::uint32_t shares,
                std::uint32_t price) {
    start(35, 'U', 1);
    be(old_id, 8);
    be(new_id, 8);
    be(shares, 4);
    be(price, 4);
    return *this;
  }

  // Runs everything written so far through the real framing loop and parser.
  BookBuilder run() const {
    BookBuilder builder;
    const ReadStats read = for_each_message(bytes_, builder);
    EXPECT_TRUE(read.complete);
    EXPECT_EQ(read.unparsed, 0u);
    return builder;
  }

 private:
  void be(std::uint64_t v, int width) {
    for (int i = width - 1; i >= 0; --i) bytes_.push_back(static_cast<std::uint8_t>(v >> (8 * i)));
  }

  // Length prefix, then the 11-byte header every message shares.
  void start(std::uint16_t length, char type, std::uint16_t locate) {
    be(length, 2);
    bytes_.push_back(static_cast<std::uint8_t>(type));
    be(locate, 2);
    be(0, 2);  // tracking number
    be(0, 6);  // timestamp
  }

  std::vector<std::uint8_t> bytes_;
};

}  // namespace

TEST(BookBuilder, SystemEventsAreKeptInArrivalOrder) {
  const BookBuilder b = Feed()
                            .system_event('O')
                            .system_event('S')
                            .add(1, 'B', 100, kP100)
                            .system_event('C')
                            .run();

  ASSERT_EQ(b.system_events().size(), 3u);
  EXPECT_EQ(b.system_events().front().code, SystemEventCode::StartOfMessages);
  EXPECT_EQ(b.system_events().back().code, SystemEventCode::EndOfMessages);
  EXPECT_EQ(b.stats().applied(), 1u);  // milestones are not book events
}

TEST(BookBuilder, TradingActionsTrackEachStocksLatestState) {
  const BookBuilder b = Feed()
                            .trading_action(1, 'T')
                            .trading_action(7, 'T')
                            .trading_action(7, 'H')  // a halt mid-session
                            .run();

  EXPECT_EQ(b.trading_state(1), TradingState::Trading);
  EXPECT_EQ(b.trading_state(7), TradingState::Halted);
  EXPECT_EQ(b.trading_state(2), TradingState::Unknown);   // never acted on
  EXPECT_EQ(b.trading_state(99), TradingState::Unknown);  // never seen at all
}

TEST(BookBuilder, StockDirectoryNamesTheLocates) {
  const BookBuilder b = Feed()
                            .directory(1, "AAPL")
                            .directory(7, "ZVZZT")
                            .add(1, 'B', 100, kP100)
                            .run();

  EXPECT_EQ(b.directory().ticker(1), "AAPL");
  EXPECT_EQ(b.directory().locate("ZVZZT"), 7);
  EXPECT_EQ(b.directory().size(), 2u);
  // Directory entries are bookkeeping, not book events.
  EXPECT_EQ(b.stats().applied(), 1u);
  EXPECT_EQ(b.stats().rejected(), 0u);
}

TEST(BookBuilder, AddsBuildBothSidesOfTheBook) {
  const BookBuilder b = Feed()
                            .add(1, 'B', 100, kP99)
                            .add(2, 'B', 200, kP100)
                            .add(3, 'S', 300, kP101)
                            .add(4, 'S', 400, kP102)
                            .run();

  const OrderBook& book = b.market().book(1);
  EXPECT_EQ(book.best_bid(), (Level{kP100, 200, 1}));
  EXPECT_EQ(book.best_ask(), (Level{kP101, 300, 1}));
  // In normal trading the best bid is below the best ask. If they met, the
  // exchange would have matched them instead of leaving both on the book.
  EXPECT_LT(book.best_bid()->price, book.best_ask()->price);
  EXPECT_EQ(b.stats().adds, 4u);
  EXPECT_EQ(b.stats().rejected(), 0u);
}

TEST(BookBuilder, AddWithMpidIsAppliedLikeAPlainAdd) {
  // 'F' is 'A' with 4 more bytes on the end. Build one by hand: the Feed
  // helper only writes 'A'.
  std::vector<std::uint8_t> bytes = {0, 40, 'F', 0, 1, 0, 0, 0, 0, 0, 0, 0, 0,
                                     0, 0, 0, 0, 0, 0, 0, 7,   // order id 7
                                     'S',                      // side
                                     0, 0, 0, 50,              // shares
                                     'T', 'E', 'S', 'T', ' ', ' ', ' ', ' ',
                                     0x00, 0x0F, 0x69, 0x50,   // price 101'0000
                                     'M', 'P', 'I', 'D'};
  BookBuilder b;
  const ReadStats read = for_each_message(bytes, b);
  ASSERT_TRUE(read.complete);
  EXPECT_EQ(b.market().book(1).best_ask(), (Level{kP101, 50, 1}));
}

TEST(BookBuilder, PartialExecutionLeavesTheRestOfTheOrder) {
  const BookBuilder b = Feed().add(1, 'S', 100, kP101).execute(1, 30).run();

  EXPECT_EQ(b.market().book(1).best_ask(), (Level{kP101, 70, 1}));
  EXPECT_EQ(b.market().find(1)->shares, 70u);
  EXPECT_EQ(b.stats().executions, 1u);
}

TEST(BookBuilder, FullExecutionRemovesTheOrderAndMovesTheBestPrice) {
  const BookBuilder b = Feed()
                            .add(1, 'S', 100, kP101)
                            .add(2, 'S', 50, kP102)
                            .execute(1, 100)
                            .run();

  EXPECT_EQ(b.market().find(1), nullptr);
  EXPECT_EQ(b.market().book(1).best_ask(), (Level{kP102, 50, 1}));
}

TEST(BookBuilder, AnOrderCanBeExecutedInSeveralPieces) {
  const BookBuilder b = Feed()
                            .add(1, 'B', 100, kP100)
                            .execute(1, 40)
                            .execute(1, 35)
                            .execute(1, 25)
                            .run();

  EXPECT_EQ(b.market().order_count(), 0u);
  EXPECT_EQ(b.market().book(1).best_bid(), std::nullopt);
  EXPECT_EQ(b.stats().executions, 3u);
}

TEST(BookBuilder, ExecutionWithPriceTakesSharesFromTheOrdersOwnLevel) {
  // Resting at $100, traded at $99: the $100 level shrinks, and no $99 level
  // appears.
  const BookBuilder b = Feed().add(1, 'B', 100, kP100).execute_at(1, 60, kP99).run();

  const OrderBook& book = b.market().book(1);
  EXPECT_EQ(book.best_bid(), (Level{kP100, 40, 1}));
  EXPECT_EQ(book.level_count(Side::Buy), 1u);
  EXPECT_EQ(b.stats().executions, 1u);
}

TEST(BookBuilder, CancelRemovesSharesButKeepsTheOrder) {
  const BookBuilder b = Feed().add(1, 'B', 100, kP100).cancel(1, 25).run();

  EXPECT_EQ(b.market().book(1).best_bid(), (Level{kP100, 75, 1}));
  EXPECT_EQ(b.stats().cancels, 1u);
}

TEST(BookBuilder, DeleteRemovesWhatIsLeftOfTheOrder) {
  const BookBuilder b = Feed()
                            .add(1, 'B', 100, kP100)
                            .add(2, 'B', 10, kP99)
                            .cancel(1, 25)
                            .del(1)
                            .run();

  EXPECT_EQ(b.market().find(1), nullptr);
  EXPECT_EQ(b.market().book(1).best_bid(), (Level{kP99, 10, 1}));
  EXPECT_EQ(b.stats().deletes, 1u);
}

TEST(BookBuilder, ReplaceMovesTheOrderToItsNewPriceAndSizeUnderANewId) {
  const BookBuilder b = Feed().add(1, 'B', 100, kP99).replace(1, 2, 60, kP100).run();

  EXPECT_EQ(b.market().find(1), nullptr);
  const Order* o = b.market().find(2);
  ASSERT_NE(o, nullptr);
  EXPECT_EQ(o->price, kP100);
  EXPECT_EQ(o->shares, 60u);

  const OrderBook& book = b.market().book(1);
  EXPECT_EQ(book.best_bid(), (Level{kP100, 60, 1}));
  EXPECT_EQ(book.level_count(Side::Buy), 1u);  // the $99 level is gone
  EXPECT_EQ(b.stats().replaces, 1u);
  EXPECT_EQ(b.stats().adds, 1u);  // a replace is not counted as an add
}

TEST(BookBuilder, ReplaceKeepsTheSideAndStockOfTheOldOrder) {
  // The replace message carries neither, so the Feed helper's locate of 1 in
  // the 'U' header would be wrong for a stock-7 order if the builder used it.
  const BookBuilder b = Feed().add(1, 'S', 100, kP102, 7).replace(1, 2, 100, kP101).run();

  EXPECT_EQ(b.market().find(2)->side, Side::Sell);
  EXPECT_EQ(b.market().find(2)->locate, 7);
  EXPECT_EQ(b.market().book(7).best_ask(), (Level{kP101, 100, 1}));
  EXPECT_EQ(b.market().book(7).best_bid(), std::nullopt);
  EXPECT_EQ(b.market().book(1).best_ask(), std::nullopt);
}

TEST(BookBuilder, AReplacedOrderCanBeReplacedAndExecutedAgain) {
  const BookBuilder b = Feed()
                            .add(1, 'S', 100, kP102)
                            .replace(1, 2, 100, kP101)
                            .replace(2, 3, 80, kP100)
                            .execute(3, 30)
                            .run();

  EXPECT_EQ(b.market().order_count(), 1u);
  EXPECT_EQ(b.market().book(1).best_ask(), (Level{kP100, 50, 1}));
  EXPECT_EQ(b.stats().rejected(), 0u);
}

TEST(BookBuilder, EventsForUnknownOrdersAreCountedAndChangeNothing) {
  const BookBuilder b = Feed()
                            .add(1, 'B', 100, kP100)
                            .execute(50, 10)
                            .execute_at(51, 10, kP99)
                            .cancel(52, 10)
                            .del(53)
                            .replace(54, 55, 10, kP101)
                            .run();

  EXPECT_EQ(b.stats().unknown_executions, 2u);
  EXPECT_EQ(b.stats().unknown_cancels, 1u);
  EXPECT_EQ(b.stats().unknown_deletes, 1u);
  EXPECT_EQ(b.stats().unknown_replaces, 1u);
  EXPECT_EQ(b.stats().rejected(), 4u + 1u);
  EXPECT_EQ(b.stats().applied(), 1u);

  EXPECT_EQ(b.market().order_count(), 1u);
  EXPECT_EQ(b.market().find(55), nullptr);  // the replacement was not added
  EXPECT_EQ(b.market().book(1).best_bid(), (Level{kP100, 100, 1}));
}

TEST(BookBuilder, ADuplicateAddIsCountedAndTheFirstOrderStands) {
  const BookBuilder b = Feed().add(1, 'B', 100, kP100).add(1, 'S', 5, kP101).run();

  EXPECT_EQ(b.stats().adds, 1u);
  EXPECT_EQ(b.stats().duplicate_adds, 1u);
  EXPECT_EQ(b.market().book(1).best_bid(), (Level{kP100, 100, 1}));
  EXPECT_EQ(b.market().book(1).best_ask(), std::nullopt);
}

TEST(BookBuilder, AScriptedSessionEndsWithTheExpectedBook) {
  const BookBuilder b = Feed()
                            .add(1, 'B', 100, kP99)
                            .add(2, 'B', 200, kP100)
                            .add(3, 'B', 50, kP100)
                            .add(4, 'S', 300, kP101)
                            .add(5, 'S', 100, kP102)
                            .execute(2, 200)            // a seller hits the best bid
                            .cancel(4, 100)             // seller trims the best ask
                            .replace(1, 6, 100, kP100)  // buyer improves to $100
                            .del(5)
                            .execute(4, 200)            // a buyer lifts the whole ask
                            .run();

  const OrderBook& book = b.market().book(1);
  EXPECT_EQ(book.best_bid(), (Level{kP100, 150, 2}));  // orders 3 and 6
  EXPECT_EQ(book.best_ask(), std::nullopt);
  EXPECT_EQ(book.level_count(Side::Buy), 1u);
  EXPECT_EQ(b.market().order_count(), 2u);

  BuildStats want;
  want.adds = 5;
  want.executions = 2;
  want.cancels = 1;
  want.deletes = 1;
  want.replaces = 1;
  EXPECT_EQ(b.stats(), want);
}
