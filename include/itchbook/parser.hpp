// Decodes one ITCH 5.0 message from raw bytes into the event structs in
// messages.hpp and hands it to a handler.
//
// The parser knows nothing about order books. It only answers "what does this
// message say?". Whoever owns the handler decides what to do about it.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

#include "itchbook/endian.hpp"
#include "itchbook/messages.hpp"

namespace itchbook {

namespace wire {

// Byte offsets from the start of a message (the type byte is offset 0).
// Every message starts with the same 11-byte header:
//   type (1) | stock locate (2) | tracking number (2) | timestamp (6)
// We never use the tracking number, so it has no offset here.
inline constexpr std::size_t kLocate = 1;
inline constexpr std::size_t kTimestamp = 5;
inline constexpr std::size_t kBody = 11;  // first byte after the header

// For every message the book uses, the body starts with an 8-byte order
// reference number. What follows differs per type:
//
//   A/F  side (1) @19 | shares (4) @20 | stock (8) @24 | price (4) @32
//   E    shares (4) @19 | match number (8) @23
//   C    shares (4) @19 | match number (8) @23 | printable (1) @31 | price (4) @32
//   X    shares (4) @19
//   D    (nothing)
//   U    new order id (8) @19 | shares (4) @27 | price (4) @31
//
// The administrative messages are the exception: their bodies have no order
// reference number.
//
//   S    event code (1) @11
//   R    stock (8) @11 | round lot size (4) @21
//   H    stock (8) @11 | trading state (1) @19
inline constexpr std::size_t kOrderId = kBody;

}  // namespace wire

// Decodes the single message that starts at `p` and calls the matching
// handler method. `size` is how many bytes are readable from `p`.
//
// Returns the number of bytes the message occupies, so the caller can step
// to the next one. Returns 0, and calls nothing, when the type is unknown or
// fewer than a full message's bytes are available. The caller must treat 0
// as "stop": there is no way to find the next message boundary.
//
// Message types the handler has no method for (system events, trades, and so
// on) are recognised and skipped: their length is returned but no handler
// method runs.
//
// `Handler` is a template parameter instead of a base class with virtual
// methods. The compiler sees the concrete handler type here, so it can
// inline the calls. A virtual call per message would cost an indirect jump
// on the hottest path in the program.
//
// A handler must provide:
//   void on_system_event(const SystemEvent&);
//   void on_stock_directory(const StockDirectory&);
//   void on_trading_action(const TradingAction&);
//   void on_add(const AddOrder&);
//   void on_executed(const OrderExecuted&);
//   void on_executed_with_price(const OrderExecutedWithPrice&);
//   void on_cancel(const OrderCancel&);
//   void on_delete(const OrderDelete&);
//   void on_replace(const OrderReplace&);
template <typename Handler>
std::size_t parse_message(const std::uint8_t* p, std::size_t size, Handler& handler) {
  if (size == 0) return 0;

  const char type = static_cast<char>(p[0]);
  const std::size_t length = message_length(type);
  if (length == 0 || size < length) return 0;

  // Reading the header here, before the switch, would be wasted work for the
  // types we skip. Each case reads only the fields it needs.
  switch (type) {
    case 'A':
    case 'F': {
      // 'F' is 'A' plus a 4-byte market participant id at the end, which the
      // book does not use. The fields we want are at the same offsets.
      AddOrder e;
      e.timestamp = load_be48(p + wire::kTimestamp);
      e.order_id = load_be64(p + wire::kOrderId);
      e.price = load_be32(p + 32);
      e.shares = load_be32(p + 20);
      e.locate = load_be16(p + wire::kLocate);
      e.side = static_cast<Side>(p[19]);
      handler.on_add(e);
      break;
    }
    case 'E': {
      OrderExecuted e;
      e.timestamp = load_be48(p + wire::kTimestamp);
      e.order_id = load_be64(p + wire::kOrderId);
      e.shares = load_be32(p + 19);
      e.locate = load_be16(p + wire::kLocate);
      handler.on_executed(e);
      break;
    }
    case 'C': {
      OrderExecutedWithPrice e;
      e.timestamp = load_be48(p + wire::kTimestamp);
      e.order_id = load_be64(p + wire::kOrderId);
      e.price = load_be32(p + 32);
      e.shares = load_be32(p + 19);
      e.locate = load_be16(p + wire::kLocate);
      e.printable = p[31] == 'Y';
      handler.on_executed_with_price(e);
      break;
    }
    case 'X': {
      OrderCancel e;
      e.timestamp = load_be48(p + wire::kTimestamp);
      e.order_id = load_be64(p + wire::kOrderId);
      e.shares = load_be32(p + 19);
      e.locate = load_be16(p + wire::kLocate);
      handler.on_cancel(e);
      break;
    }
    case 'D': {
      OrderDelete e;
      e.timestamp = load_be48(p + wire::kTimestamp);
      e.order_id = load_be64(p + wire::kOrderId);
      e.locate = load_be16(p + wire::kLocate);
      handler.on_delete(e);
      break;
    }
    case 'U': {
      OrderReplace e;
      e.timestamp = load_be48(p + wire::kTimestamp);
      e.old_order_id = load_be64(p + wire::kOrderId);
      e.new_order_id = load_be64(p + 19);
      e.price = load_be32(p + 31);
      e.shares = load_be32(p + 27);
      e.locate = load_be16(p + wire::kLocate);
      handler.on_replace(e);
      break;
    }
    case 'S': {
      SystemEvent e;
      e.timestamp = load_be48(p + wire::kTimestamp);
      e.code = static_cast<SystemEventCode>(p[wire::kBody]);
      handler.on_system_event(e);
      break;
    }
    case 'H': {
      TradingAction e;
      e.timestamp = load_be48(p + wire::kTimestamp);
      e.locate = load_be16(p + wire::kLocate);
      e.state = static_cast<TradingState>(p[19]);
      handler.on_trading_action(e);
      break;
    }
    case 'R': {
      StockDirectory e;
      e.timestamp = load_be48(p + wire::kTimestamp);
      std::memcpy(e.stock.data(), p + wire::kBody, e.stock.size());
      e.round_lot_size = load_be32(p + 21);
      e.locate = load_be16(p + wire::kLocate);
      handler.on_stock_directory(e);
      break;
    }
    default:
      break;  // a defined type the book ignores
  }
  return length;
}

}  // namespace itchbook
