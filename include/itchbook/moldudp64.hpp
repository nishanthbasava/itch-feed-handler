// Reassembles a MoldUDP64 packet stream into ITCH messages.
//
// The capture files are one long byte stream, but the live feed is UDP
// multicast, and UDP drops, duplicates, and reorders packets. MoldUDP64 is
// Nasdaq's envelope that makes that detectable: every packet says which
// session it belongs to, the sequence number of its first message, and how
// many messages it carries:
//
//   | session (10) | sequence (8) | count (2) | len (2) | message | len ...
//
// A count of zero is a heartbeat (the sender saying "the next message will
// be number N"), and 0xFFFF means the session is over.
//
// MoldFeed tracks the next sequence number it expects and compares every
// packet against it. Messages already seen are dropped as duplicates;
// a jump forward is counted as a gap, with how many messages it skipped.
// Gap *detection* is this class's job; requesting the missing range from
// the re-request server is its caller's, which is why the stats expose
// exactly what such a request needs.
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <string_view>

#include "itchbook/endian.hpp"
#include "itchbook/parser.hpp"

namespace itchbook {

struct MoldStats {
  std::uint64_t packets = 0;     // well-formed packets of our session, heartbeats included
  std::uint64_t heartbeats = 0;
  std::uint64_t messages = 0;    // message blocks handed to the parser
  std::uint64_t unparsed = 0;    // blocks the parser rejected
  std::uint64_t duplicates = 0;  // blocks dropped because we had already seen them
  std::uint64_t gaps = 0;        // times the sequence jumped forward
  std::uint64_t lost = 0;        // messages those jumps skipped past
  std::uint64_t foreign = 0;     // packets of some other session
  std::uint64_t malformed = 0;   // packets whose bytes contradict their own framing
  bool ended = false;            // the end-of-session packet arrived

  friend bool operator==(const MoldStats&, const MoldStats&) = default;
};

class MoldFeed {
 public:
  // Consumes one UDP packet. Messages not seen before go to the handler in
  // sequence order; everything else is accounted for in stats().
  template <typename Handler>
  void on_packet(std::span<const std::uint8_t> packet, Handler& handler) {
    if (packet.size() < kHeader) {
      ++stats_.malformed;
      return;
    }

    // The first packet names the session; afterwards, packets for any other
    // session are someone else's feed arriving on our socket.
    if (!started_) {
      std::memcpy(session_.data(), packet.data(), session_.size());
      expected_ = load_be64(packet.data() + kSequence);
      started_ = true;
    } else if (std::memcmp(session_.data(), packet.data(), session_.size()) != 0) {
      ++stats_.foreign;
      return;
    }

    const std::uint64_t sequence = load_be64(packet.data() + kSequence);
    const std::uint16_t count = load_be16(packet.data() + kCount);

    if (sequence > expected_) {  // messages expected_ .. sequence-1 never came
      ++stats_.gaps;
      stats_.lost += sequence - expected_;
      expected_ = sequence;
    }

    if (count == kEndOfSession) {
      stats_.ended = true;
      ++stats_.packets;
      return;
    }
    if (count == 0) ++stats_.heartbeats;

    // Walk the message blocks. A packet that ends in the middle of a block,
    // or carries bytes beyond its last one, contradicts its own count and
    // is malformed — but the messages delivered before that stay delivered,
    // and expected_ keeps up with them so they are not taken again.
    const std::uint8_t* p = packet.data() + kHeader;
    std::size_t remaining = packet.size() - kHeader;
    std::uint64_t seq = sequence;
    for (std::uint16_t i = 0; i < count; ++i) {
      if (remaining < 2 || remaining - 2 < load_be16(p)) {
        ++stats_.malformed;
        return;
      }
      const std::size_t length = load_be16(p);
      if (seq < expected_) {
        ++stats_.duplicates;  // a resend of something we already applied
      } else if (parse_message(p + 2, length, handler) == length && length != 0) {
        ++stats_.messages;
        expected_ = seq + 1;
      } else {
        ++stats_.unparsed;
        expected_ = seq + 1;  // rejected, but its sequence number is spent
      }
      ++seq;
      p += 2 + length;
      remaining -= 2 + length;
    }
    if (remaining != 0) {
      ++stats_.malformed;
      return;
    }
    ++stats_.packets;
  }

  // The session the first packet named, without its space padding.
  std::string_view session() const {
    std::size_t len = session_.size();
    while (len > 0 && session_[len - 1] == ' ') --len;
    return {session_.data(), len};
  }

  // The sequence number the next message should carry. What a gap re-request
  // would ask for: `lost` messages starting before this point.
  std::uint64_t next_sequence() const noexcept { return expected_; }

  const MoldStats& stats() const noexcept { return stats_; }

 private:
  // Byte offsets inside the packet header.
  static constexpr std::size_t kSequence = 10;
  static constexpr std::size_t kCount = 18;
  static constexpr std::size_t kHeader = 20;
  static constexpr std::uint16_t kEndOfSession = 0xFFFF;

  std::array<char, 10> session_{};
  std::uint64_t expected_ = 0;
  bool started_ = false;
  MoldStats stats_;
};

}  // namespace itchbook
