#include "itchbook/moldudp64.hpp"

#include <gtest/gtest.h>

#include <cstdint>
#include <string_view>
#include <vector>

using namespace itchbook;

namespace {

using Bytes = std::vector<std::uint8_t>;

void put_be(Bytes& out, std::uint64_t v, int width) {
  for (int i = width - 1; i >= 0; --i) out.push_back(static_cast<std::uint8_t>(v >> (8 * i)));
}

// An Order Delete ('D', 19 bytes) for the given order id, without framing.
Bytes delete_message(std::uint64_t order_id) {
  Bytes m;
  m.push_back('D');
  put_be(m, 1, 2);      // locate
  put_be(m, 0, 2);      // tracking number
  put_be(m, 1'000, 6);  // timestamp
  put_be(m, order_id, 8);
  return m;
}

// Builds one MoldUDP64 packet, byte by byte, the way the exchange would.
class Packet {
 public:
  Packet(std::string_view session, std::uint64_t sequence) {
    for (std::size_t i = 0; i < 10; ++i) {
      bytes_.push_back(static_cast<std::uint8_t>(i < session.size() ? session[i] : ' '));
    }
    put_be(bytes_, sequence, 8);
    put_be(bytes_, 0, 2);  // message count; add() keeps it current
  }

  Packet& add(const Bytes& message) {
    put_be(bytes_, message.size(), 2);
    bytes_.insert(bytes_.end(), message.begin(), message.end());
    ++count_;
    bytes_[18] = static_cast<std::uint8_t>(count_ >> 8);
    bytes_[19] = static_cast<std::uint8_t>(count_ & 0xFF);
    return *this;
  }

  Packet& count(std::uint16_t forced) {  // for packets that lie
    bytes_[18] = static_cast<std::uint8_t>(forced >> 8);
    bytes_[19] = static_cast<std::uint8_t>(forced & 0xFF);
    return *this;
  }

  Packet& trailing_junk() {
    bytes_.push_back(0xEE);
    return *this;
  }

  const Bytes& bytes() const { return bytes_; }

 private:
  Bytes bytes_;
  std::uint16_t count_ = 0;
};

struct Recorder {
  std::vector<std::uint64_t> deleted;
  void on_system_event(const SystemEvent&) {}
  void on_stock_directory(const StockDirectory&) {}
  void on_trading_action(const TradingAction&) {}
  void on_add(const AddOrder&) {}
  void on_executed(const OrderExecuted&) {}
  void on_executed_with_price(const OrderExecutedWithPrice&) {}
  void on_cancel(const OrderCancel&) {}
  void on_delete(const OrderDelete& e) { deleted.push_back(e.order_id); }
  void on_replace(const OrderReplace&) {}
};

}  // namespace

TEST(MoldFeed, MessagesFlowInSequenceAcrossPackets) {
  MoldFeed feed;
  Recorder r;
  feed.on_packet(Packet("DAY1", 1).add(delete_message(10)).add(delete_message(11)).bytes(), r);
  feed.on_packet(Packet("DAY1", 3).add(delete_message(12)).bytes(), r);

  EXPECT_EQ(r.deleted, (std::vector<std::uint64_t>{10, 11, 12}));
  EXPECT_EQ(feed.session(), "DAY1");
  EXPECT_EQ(feed.next_sequence(), 4u);

  MoldStats want;
  want.packets = 2;
  want.messages = 3;
  EXPECT_EQ(feed.stats(), want);
}

TEST(MoldFeed, AHeartbeatCarriesNoMessages) {
  MoldFeed feed;
  Recorder r;
  feed.on_packet(Packet("DAY1", 1).add(delete_message(10)).bytes(), r);
  feed.on_packet(Packet("DAY1", 2).bytes(), r);  // "next will be number 2"

  EXPECT_EQ(r.deleted.size(), 1u);
  EXPECT_EQ(feed.stats().heartbeats, 1u);
  EXPECT_EQ(feed.stats().gaps, 0u);
  EXPECT_EQ(feed.next_sequence(), 2u);
}

TEST(MoldFeed, AJumpForwardIsAGapOfTheSkippedMessages) {
  MoldFeed feed;
  Recorder r;
  feed.on_packet(Packet("DAY1", 1).add(delete_message(10)).bytes(), r);
  feed.on_packet(Packet("DAY1", 5).add(delete_message(14)).bytes(), r);  // 2,3,4 lost

  EXPECT_EQ(r.deleted, (std::vector<std::uint64_t>{10, 14}));
  EXPECT_EQ(feed.stats().gaps, 1u);
  EXPECT_EQ(feed.stats().lost, 3u);
  EXPECT_EQ(feed.next_sequence(), 6u);
}

// A heartbeat is how a quiet stream reveals a loss: nothing else is coming,
// but the sender's "next is N" shows we are behind.
TEST(MoldFeed, AHeartbeatCanRevealAGap) {
  MoldFeed feed;
  Recorder r;
  feed.on_packet(Packet("DAY1", 1).add(delete_message(10)).bytes(), r);
  feed.on_packet(Packet("DAY1", 7).bytes(), r);

  EXPECT_EQ(feed.stats().gaps, 1u);
  EXPECT_EQ(feed.stats().lost, 5u);
  EXPECT_EQ(feed.next_sequence(), 7u);
}

TEST(MoldFeed, ARepeatedPacketIsDroppedAsDuplicates) {
  MoldFeed feed;
  Recorder r;
  const Packet p = Packet("DAY1", 1).add(delete_message(10)).add(delete_message(11));
  feed.on_packet(p.bytes(), r);
  feed.on_packet(p.bytes(), r);  // UDP delivered it twice

  EXPECT_EQ(r.deleted, (std::vector<std::uint64_t>{10, 11}));
  EXPECT_EQ(feed.stats().duplicates, 2u);
  EXPECT_EQ(feed.stats().messages, 2u);
  EXPECT_EQ(feed.next_sequence(), 3u);
}

TEST(MoldFeed, AnOverlappingPacketDeliversOnlyTheUnseenTail) {
  MoldFeed feed;
  Recorder r;
  feed.on_packet(Packet("DAY1", 1).add(delete_message(10)).add(delete_message(11)).bytes(), r);
  // A retransmission straddling what we have: message 2 again, then a new 3.
  feed.on_packet(Packet("DAY1", 2).add(delete_message(11)).add(delete_message(12)).bytes(), r);

  EXPECT_EQ(r.deleted, (std::vector<std::uint64_t>{10, 11, 12}));
  EXPECT_EQ(feed.stats().duplicates, 1u);
  EXPECT_EQ(feed.stats().messages, 3u);
  EXPECT_EQ(feed.next_sequence(), 4u);
}

TEST(MoldFeed, EndOfSessionIsReported) {
  MoldFeed feed;
  Recorder r;
  feed.on_packet(Packet("DAY1", 1).add(delete_message(10)).bytes(), r);
  feed.on_packet(Packet("DAY1", 2).count(0xFFFF).bytes(), r);

  EXPECT_TRUE(feed.stats().ended);
  EXPECT_EQ(feed.stats().packets, 2u);
}

TEST(MoldFeed, PacketsOfAnotherSessionAreIgnored) {
  MoldFeed feed;
  Recorder r;
  feed.on_packet(Packet("DAY1", 1).add(delete_message(10)).bytes(), r);
  feed.on_packet(Packet("DAY2", 2).add(delete_message(99)).bytes(), r);

  EXPECT_EQ(r.deleted, (std::vector<std::uint64_t>{10}));
  EXPECT_EQ(feed.stats().foreign, 1u);
  EXPECT_EQ(feed.session(), "DAY1");
}

TEST(MoldFeed, ARuntPacketIsMalformed) {
  MoldFeed feed;
  Recorder r;
  const Bytes runt{'D', 'A', 'Y', '1'};
  feed.on_packet(runt, r);

  EXPECT_EQ(feed.stats().malformed, 1u);
  EXPECT_EQ(feed.stats().packets, 0u);
}

// The count says two messages but the bytes hold one. What was delivered
// before the lie was found stays delivered, and is not taken again later.
TEST(MoldFeed, APacketShorterThanItsCountIsMalformed) {
  MoldFeed feed;
  Recorder r;
  feed.on_packet(Packet("DAY1", 1).add(delete_message(10)).count(2).bytes(), r);

  EXPECT_EQ(r.deleted, (std::vector<std::uint64_t>{10}));
  EXPECT_EQ(feed.stats().malformed, 1u);
  EXPECT_EQ(feed.next_sequence(), 2u);

  feed.on_packet(Packet("DAY1", 1).add(delete_message(10)).add(delete_message(11)).bytes(), r);
  EXPECT_EQ(r.deleted, (std::vector<std::uint64_t>{10, 11}));  // 10 was not re-applied
}

TEST(MoldFeed, BytesBeyondTheLastMessageAreMalformed) {
  MoldFeed feed;
  Recorder r;
  feed.on_packet(Packet("DAY1", 1).add(delete_message(10)).trailing_junk().bytes(), r);

  EXPECT_EQ(r.deleted, (std::vector<std::uint64_t>{10}));
  EXPECT_EQ(feed.stats().malformed, 1u);
  EXPECT_EQ(feed.stats().packets, 0u);
}
