// Reports every change of a stock's best bid or offer to a listener.
//
// The book answers "what is the market now"; a strategy usually wants to
// know the moment that answer changes. BboTap sits where the BookBuilder
// would — it is a parser handler too — applies each event through its own
// builder, and compares the affected stock's top of book before and after.
// Only a real change reaches the listener: the torrent of adds and cancels
// deeper in the book is absorbed here.
//
// Cost: two best-of-book reads per event, which on the vector book is a
// look at the back of two arrays. Nothing is paid by programs that do not
// use the tap; the builder alone stays the fast path.
//
// A listener must provide:
//   void on_bbo(const Bbo&);
#pragma once

#include <optional>

#include "itchbook/book_builder.hpp"
#include "itchbook/messages.hpp"
#include "itchbook/order_book.hpp"

namespace itchbook {

// One stock's top of book, at the event that changed it. Either side can be
// empty: a one-sided market is normal before the open.
struct Bbo {
  Timestamp timestamp;  // of the event that moved the top
  StockLocate locate;
  std::optional<Level> bid;
  std::optional<Level> ask;

  friend bool operator==(const Bbo&, const Bbo&) = default;
};

template <typename Listener>
class BboTap {
 public:
  explicit BboTap(Listener& listener) : listener_(&listener) {}

  // The administrative messages never move a top of book.
  void on_system_event(const SystemEvent& e) { builder_.on_system_event(e); }
  void on_stock_directory(const StockDirectory& e) { builder_.on_stock_directory(e); }
  void on_trading_action(const TradingAction& e) { builder_.on_trading_action(e); }

  void on_add(const AddOrder& e) {
    watching(e.locate, e.timestamp, [&] { builder_.on_add(e); });
  }
  void on_executed(const OrderExecuted& e) {
    watching(locate_of(e.order_id, e.locate), e.timestamp, [&] { builder_.on_executed(e); });
  }
  void on_executed_with_price(const OrderExecutedWithPrice& e) {
    watching(locate_of(e.order_id, e.locate), e.timestamp,
             [&] { builder_.on_executed_with_price(e); });
  }
  void on_cancel(const OrderCancel& e) {
    watching(locate_of(e.order_id, e.locate), e.timestamp, [&] { builder_.on_cancel(e); });
  }
  void on_delete(const OrderDelete& e) {
    watching(locate_of(e.order_id, e.locate), e.timestamp, [&] { builder_.on_delete(e); });
  }
  void on_replace(const OrderReplace& e) {
    watching(locate_of(e.old_order_id, e.locate), e.timestamp, [&] { builder_.on_replace(e); });
  }

  const BookBuilder& builder() const noexcept { return builder_; }

 private:
  // The stock an order event will act on. The builder trusts the resting
  // order over the message header (see BookBuilder::on_replace), so the tap
  // must watch the same book the builder will touch.
  StockLocate locate_of(OrderId id, StockLocate header_locate) const {
    const Order* o = builder_.market().find(id);
    return o != nullptr ? o->locate : header_locate;
  }

  template <typename Apply>
  void watching(StockLocate locate, Timestamp timestamp, Apply&& apply) {
    const OrderBook& before = builder_.market().book(locate);
    const std::optional<Level> bid = before.best_bid();
    const std::optional<Level> ask = before.best_ask();

    apply();

    // Re-fetched on purpose: applying an add can grow the market's book
    // vector, which moves the books under any reference held across it.
    const OrderBook& after = builder_.market().book(locate);
    if (after.best_bid() != bid || after.best_ask() != ask) {
      listener_->on_bbo(Bbo{timestamp, locate, after.best_bid(), after.best_ask()});
    }
  }

  BookBuilder builder_;
  Listener* listener_;
};

}  // namespace itchbook
