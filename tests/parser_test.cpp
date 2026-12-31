#include "itchbook/parser.hpp"

#include <gtest/gtest.h>

#include <cstdint>
#include <memory>
#include <string_view>
#include <vector>

using namespace itchbook;

namespace {

// Builds a message byte by byte, the way Nasdaq would put it on the wire.
// The tests write big-endian bytes by hand here, on purpose: if they used
// the same load_be functions as the parser, a bug in those would cancel out.
class Wire {
 public:
  Wire& u8(std::uint8_t v) {
    bytes_.push_back(v);
    return *this;
  }
  Wire& ch(char c) { return u8(static_cast<std::uint8_t>(c)); }
  Wire& be(std::uint64_t v, int width) {
    for (int i = width - 1; i >= 0; --i) u8(static_cast<std::uint8_t>(v >> (8 * i)));
    return *this;
  }
  Wire& pad(int n) {
    for (int i = 0; i < n; ++i) u8(0xEE);  // filler the parser must not interpret
    return *this;
  }
  // type | locate | tracking number | timestamp
  Wire& header(char type, std::uint16_t locate, std::uint64_t timestamp) {
    return ch(type).be(locate, 2).be(0xBEEF, 2).be(timestamp, 6);
  }
  const std::uint8_t* data() const { return bytes_.data(); }
  std::size_t size() const { return bytes_.size(); }

 private:
  std::vector<std::uint8_t> bytes_;
};

// Remembers the last event of each kind and how many calls it received.
struct Recorder {
  int calls = 0;
  SystemEvent system_event{};
  StockDirectory directory{};
  TradingAction trading_action{};
  AddOrder add{};
  OrderExecuted executed{};
  OrderExecutedWithPrice executed_with_price{};
  OrderCancel cancel{};
  OrderDelete del{};
  OrderReplace replace{};

  void on_system_event(const SystemEvent& e) { ++calls; system_event = e; }
  void on_stock_directory(const StockDirectory& e) { ++calls; directory = e; }
  void on_trading_action(const TradingAction& e) { ++calls; trading_action = e; }
  void on_add(const AddOrder& e) { ++calls; add = e; }
  void on_executed(const OrderExecuted& e) { ++calls; executed = e; }
  void on_executed_with_price(const OrderExecutedWithPrice& e) { ++calls; executed_with_price = e; }
  void on_cancel(const OrderCancel& e) { ++calls; cancel = e; }
  void on_delete(const OrderDelete& e) { ++calls; del = e; }
  void on_replace(const OrderReplace& e) { ++calls; replace = e; }
};

// 09:30:00.000000001 as nanoseconds since midnight. Needs more than 32 bits,
// so a parser that read only 4 of the 6 timestamp bytes would fail.
constexpr std::uint64_t kTs = 34'200'000'000'001ull;

Wire add_order(char type) {
  Wire w;
  w.header(type, 42, kTs).be(0x0102030405060708ull, 8).ch('S').be(300, 4);
  w.pad(8);              // stock symbol, unused
  w.be(1'234'500, 4);    // $123.45
  if (type == 'F') w.pad(4);  // attribution
  return w;
}

}  // namespace

TEST(Parser, AddOrder) {
  const Wire w = add_order('A');
  ASSERT_EQ(w.size(), 36u);
  Recorder r;
  EXPECT_EQ(parse_message(w.data(), w.size(), r), 36u);
  EXPECT_EQ(r.calls, 1);
  EXPECT_EQ(r.add.timestamp, kTs);
  EXPECT_EQ(r.add.order_id, 0x0102030405060708ull);
  EXPECT_EQ(r.add.price, 1'234'500u);
  EXPECT_EQ(r.add.shares, 300u);
  EXPECT_EQ(r.add.locate, 42);
  EXPECT_EQ(r.add.side, Side::Sell);
}

TEST(Parser, AddOrderWithAttributionDecodesLikeAddOrder) {
  const Wire w = add_order('F');
  ASSERT_EQ(w.size(), 40u);
  Recorder r;
  EXPECT_EQ(parse_message(w.data(), w.size(), r), 40u);
  EXPECT_EQ(r.calls, 1);
  EXPECT_EQ(r.add.order_id, 0x0102030405060708ull);
  EXPECT_EQ(r.add.price, 1'234'500u);
  EXPECT_EQ(r.add.shares, 300u);
  EXPECT_EQ(r.add.side, Side::Sell);
}

TEST(Parser, OrderExecuted) {
  Wire w;
  w.header('E', 7, kTs).be(99, 8).be(150, 4).pad(8);  // match number unused
  ASSERT_EQ(w.size(), 31u);
  Recorder r;
  EXPECT_EQ(parse_message(w.data(), w.size(), r), 31u);
  EXPECT_EQ(r.calls, 1);
  EXPECT_EQ(r.executed.timestamp, kTs);
  EXPECT_EQ(r.executed.order_id, 99u);
  EXPECT_EQ(r.executed.shares, 150u);
  EXPECT_EQ(r.executed.locate, 7);
}

TEST(Parser, OrderExecutedWithPrice) {
  Wire w;
  w.header('C', 7, kTs).be(99, 8).be(150, 4).pad(8).ch('Y').be(1'000'000, 4);
  ASSERT_EQ(w.size(), 36u);
  Recorder r;
  EXPECT_EQ(parse_message(w.data(), w.size(), r), 36u);
  EXPECT_EQ(r.calls, 1);
  EXPECT_EQ(r.executed_with_price.order_id, 99u);
  EXPECT_EQ(r.executed_with_price.shares, 150u);
  EXPECT_EQ(r.executed_with_price.price, 1'000'000u);
  EXPECT_TRUE(r.executed_with_price.printable);
}

TEST(Parser, NonPrintableExecution) {
  Wire w;
  w.header('C', 7, kTs).be(99, 8).be(150, 4).pad(8).ch('N').be(1'000'000, 4);
  Recorder r;
  EXPECT_EQ(parse_message(w.data(), w.size(), r), 36u);
  EXPECT_FALSE(r.executed_with_price.printable);
}

TEST(Parser, OrderCancel) {
  Wire w;
  w.header('X', 7, kTs).be(99, 8).be(25, 4);
  ASSERT_EQ(w.size(), 23u);
  Recorder r;
  EXPECT_EQ(parse_message(w.data(), w.size(), r), 23u);
  EXPECT_EQ(r.calls, 1);
  EXPECT_EQ(r.cancel.order_id, 99u);
  EXPECT_EQ(r.cancel.shares, 25u);
  EXPECT_EQ(r.cancel.locate, 7);
}

TEST(Parser, OrderDelete) {
  Wire w;
  w.header('D', 7, kTs).be(99, 8);
  ASSERT_EQ(w.size(), 19u);
  Recorder r;
  EXPECT_EQ(parse_message(w.data(), w.size(), r), 19u);
  EXPECT_EQ(r.calls, 1);
  EXPECT_EQ(r.del.timestamp, kTs);
  EXPECT_EQ(r.del.order_id, 99u);
  EXPECT_EQ(r.del.locate, 7);
}

TEST(Parser, OrderReplace) {
  Wire w;
  w.header('U', 7, kTs).be(99, 8).be(100, 8).be(500, 4).be(2'000'000, 4);
  ASSERT_EQ(w.size(), 35u);
  Recorder r;
  EXPECT_EQ(parse_message(w.data(), w.size(), r), 35u);
  EXPECT_EQ(r.calls, 1);
  EXPECT_EQ(r.replace.old_order_id, 99u);
  EXPECT_EQ(r.replace.new_order_id, 100u);
  EXPECT_EQ(r.replace.shares, 500u);
  EXPECT_EQ(r.replace.price, 2'000'000u);
  EXPECT_EQ(r.replace.locate, 7);
}

TEST(Parser, SystemEvent) {
  Wire w;
  w.header('S', 0, kTs).ch('Q');
  ASSERT_EQ(w.size(), 12u);
  Recorder r;
  EXPECT_EQ(parse_message(w.data(), w.size(), r), 12u);
  EXPECT_EQ(r.calls, 1);
  EXPECT_EQ(r.system_event.timestamp, kTs);
  EXPECT_EQ(r.system_event.code, SystemEventCode::StartOfMarketHours);
}

TEST(Parser, TradingAction) {
  Wire w;
  w.header('H', 42, kTs);
  w.pad(8);      // stock symbol, unused: the locate identifies the stock
  w.ch('H');     // halted
  w.pad(5);      // reserved byte and the reason code
  ASSERT_EQ(w.size(), 25u);
  Recorder r;
  EXPECT_EQ(parse_message(w.data(), w.size(), r), 25u);
  EXPECT_EQ(r.calls, 1);
  EXPECT_EQ(r.trading_action.timestamp, kTs);
  EXPECT_EQ(r.trading_action.locate, 42);
  EXPECT_EQ(r.trading_action.state, TradingState::Halted);
}

TEST(Parser, StockDirectory) {
  Wire w;
  w.header('R', 42, kTs);
  for (char c : {'A', 'A', 'P', 'L', ' ', ' ', ' ', ' '}) w.ch(c);
  w.pad(2);        // market category, financial status
  w.be(100, 4);    // round lot size
  w.pad(14);       // the rest of the entry, unused
  ASSERT_EQ(w.size(), 39u);
  Recorder r;
  EXPECT_EQ(parse_message(w.data(), w.size(), r), 39u);
  EXPECT_EQ(r.calls, 1);
  EXPECT_EQ(r.directory.timestamp, kTs);
  EXPECT_EQ(r.directory.locate, 42);
  EXPECT_EQ(std::string_view(r.directory.stock.data(), 8), "AAPL    ");
  EXPECT_EQ(r.directory.round_lot_size, 100u);
}

// A Reg SHO restriction is a real message, so its length is returned and the
// caller can step over it, but the handler has no method for it.
TEST(Parser, IgnoredTypeIsSkippedWithoutCallingHandler) {
  Wire w;
  w.header('Y', 0, kTs).pad(9);
  ASSERT_EQ(w.size(), 20u);
  Recorder r;
  EXPECT_EQ(parse_message(w.data(), w.size(), r), 20u);
  EXPECT_EQ(r.calls, 0);
}

TEST(Parser, UnknownTypeReturnsZero) {
  Wire w;
  w.header('Z', 0, kTs).pad(20);
  Recorder r;
  EXPECT_EQ(parse_message(w.data(), w.size(), r), 0u);
  EXPECT_EQ(r.calls, 0);
}

TEST(Parser, EmptyInputReturnsZero) {
  Recorder r;
  const std::uint8_t byte = 'A';
  EXPECT_EQ(parse_message(&byte, 0, r), 0u);
  EXPECT_EQ(r.calls, 0);
}

// The buffer holds exactly one byte fewer than a full Add Order, on the heap.
// The parser must refuse it; if it read anyway, AddressSanitizer would report
// a heap-buffer-overflow in the debug preset.
TEST(Parser, TruncatedMessageReturnsZeroAndReadsNothing) {
  const Wire full = add_order('A');
  auto b = std::make_unique<std::uint8_t[]>(35);
  for (std::size_t i = 0; i < 35; ++i) b[i] = full.data()[i];
  Recorder r;
  EXPECT_EQ(parse_message(b.get(), 35, r), 0u);
  EXPECT_EQ(r.calls, 0);
}

// Two messages back to back: the returned length is what moves the caller
// from one to the next, so this is the loop the file reader will run.
TEST(Parser, ReturnedLengthStepsToTheNextMessage) {
  Wire w = add_order('A');
  w.header('D', 42, kTs + 1).be(0x0102030405060708ull, 8);
  Recorder r;
  std::size_t offset = 0;
  while (offset < w.size()) {
    const std::size_t n = parse_message(w.data() + offset, w.size() - offset, r);
    ASSERT_NE(n, 0u);
    offset += n;
  }
  EXPECT_EQ(offset, w.size());
  EXPECT_EQ(r.calls, 2);
  EXPECT_EQ(r.del.order_id, r.add.order_id);
  EXPECT_EQ(r.del.timestamp, kTs + 1);
}
