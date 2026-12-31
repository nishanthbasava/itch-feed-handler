// Types shared by the parser and the order books.
//
// Layouts and lengths come from the Nasdaq TotalView-ITCH 5.0 specification.
// The structs here are *decoded* events in host byte order. They are not the
// wire layout: the parser fills them in field by field.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace itchbook {

using OrderId = std::uint64_t;      // "Order Reference Number", unique per day
using Quantity = std::uint32_t;     // shares
using Timestamp = std::uint64_t;    // nanoseconds since midnight (6 bytes on the wire)
using StockLocate = std::uint16_t;  // small per-day integer identifying a stock

// Prices are fixed-point integers with 4 implied decimal places:
// 1'234'500 means $123.4500. We never convert to floating point for book
// logic; integers compare exactly and are faster.
using Price = std::uint32_t;
inline constexpr Price kPriceScale = 10'000;

constexpr double to_dollars(Price p) noexcept {
  return static_cast<double>(p) / kPriceScale;
}

// The underlying values are the characters ITCH puts on the wire.
enum class Side : std::uint8_t { Buy = 'B', Sell = 'S' };

// The day's session milestones, in the order they arrive.
enum class SystemEventCode : std::uint8_t {
  StartOfMessages = 'O',  // nothing precedes this
  StartOfSystemHours = 'S',
  StartOfMarketHours = 'Q',
  EndOfMarketHours = 'M',
  EndOfSystemHours = 'E',
  EndOfMessages = 'C',  // nothing follows this
};

// Whether a stock may trade right now. Unknown is ours, not the wire's: it
// means no trading action has been seen for the stock yet.
enum class TradingState : std::uint8_t {
  Unknown = 0,
  Halted = 'H',
  Paused = 'P',
  QuotationOnly = 'Q',
  Trading = 'T',
};

// Total size in bytes of a message of the given type, including the 1-byte
// type itself. Returns 0 for a type this spec version does not define.
constexpr std::size_t message_length(char type) noexcept {
  switch (type) {
    case 'S': return 12;  // System Event
    case 'R': return 39;  // Stock Directory
    case 'H': return 25;  // Stock Trading Action
    case 'Y': return 20;  // Reg SHO Restriction
    case 'L': return 26;  // Market Participant Position
    case 'V': return 35;  // MWCB Decline Level
    case 'W': return 12;  // MWCB Status
    case 'K': return 28;  // IPO Quoting Period Update
    case 'J': return 35;  // LULD Auction Collar
    case 'h': return 21;  // Operational Halt
    case 'A': return 36;  // Add Order
    case 'F': return 40;  // Add Order with MPID Attribution
    case 'E': return 31;  // Order Executed
    case 'C': return 36;  // Order Executed With Price
    case 'X': return 23;  // Order Cancel
    case 'D': return 19;  // Order Delete
    case 'U': return 35;  // Order Replace
    case 'P': return 44;  // Trade (Non-Cross)
    case 'Q': return 40;  // Cross Trade
    case 'B': return 19;  // Broken Trade
    case 'I': return 50;  // Net Order Imbalance Indicator
    case 'N': return 20;  // Retail Price Improvement Indicator
    case 'O': return 48;  // Direct Listing with Capital Raise
    default:  return 0;
  }
}

// The events that change the book. Members are ordered widest first so the
// compiler inserts no padding between them (see the size checks in the tests).

// 'S': one of the six session milestones happened.
struct SystemEvent {
  Timestamp timestamp;
  SystemEventCode code;
};

// 'H': a stock's trading state changed, for example a volatility halt and
// the resumption after it.
struct TradingAction {
  Timestamp timestamp;
  StockLocate locate;
  TradingState state;
};

// 'R': one entry of the day's stock directory, sent for every stock before
// the market opens. It names the locate code all later messages use.
struct StockDirectory {
  Timestamp timestamp;
  std::array<char, 8> stock;  // the ticker, left-justified, space-padded
  Quantity round_lot_size;
  StockLocate locate;
};

// 'A' and 'F': a new order rests on the book.
struct AddOrder {
  Timestamp timestamp;
  OrderId order_id;
  Price price;
  Quantity shares;
  StockLocate locate;
  Side side;
};

// 'E': part or all of an order traded at its own price.
struct OrderExecuted {
  Timestamp timestamp;
  OrderId order_id;
  Quantity shares;  // shares executed by this message
  StockLocate locate;
};

// 'C': part or all of an order traded at a price different from its own.
struct OrderExecutedWithPrice {
  Timestamp timestamp;
  OrderId order_id;
  Price price;      // execution price; the order's resting price is unchanged
  Quantity shares;  // shares executed by this message
  StockLocate locate;
  bool printable;
};

// 'X': some shares were cancelled; the rest of the order stays.
struct OrderCancel {
  Timestamp timestamp;
  OrderId order_id;
  Quantity shares;  // shares removed by this message
  StockLocate locate;
};

// 'D': the whole order is removed.
struct OrderDelete {
  Timestamp timestamp;
  OrderId order_id;
  StockLocate locate;
};

// 'U': the old order is removed and a new one with a new id takes its place,
// on the same side and in the same stock.
struct OrderReplace {
  Timestamp timestamp;
  OrderId old_order_id;
  OrderId new_order_id;
  Price price;
  Quantity shares;
  StockLocate locate;
};

}  // namespace itchbook
