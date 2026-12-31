// Applies decoded ITCH events to a Market.
//
// This is the handler the parser calls: it has the on_* methods and turns
// each event into one or two Market operations. It is the only place that
// knows what an ITCH event *means* for the book:
//
//   add                  -> Market::add
//   executed, cancel     -> Market::reduce   (some shares leave; the order
//   executed with price                       goes too once it has none left)
//   delete               -> Market::remove
//   replace              -> Market::remove the old id, Market::add the new
//
// It also counts what it applied and what it could not apply. On a complete,
// correctly decoded day every count in the "could not apply" group is zero,
// which is what the replay check asserts.
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include "itchbook/directory.hpp"
#include "itchbook/messages.hpp"
#include "itchbook/order_book.hpp"

namespace itchbook {

struct BuildStats {
  // Events applied to the market.
  std::uint64_t adds = 0;
  std::uint64_t executions = 0;  // 'E' and 'C' together
  std::uint64_t cancels = 0;
  std::uint64_t deletes = 0;
  std::uint64_t replaces = 0;

  // Events that could not be applied. Each one means the book no longer
  // matches the exchange's: a message was lost, or we decoded one wrongly.
  std::uint64_t duplicate_adds = 0;      // add for an id that is already live
  std::uint64_t unknown_executions = 0;  // the rest: the id is not live
  std::uint64_t unknown_cancels = 0;
  std::uint64_t unknown_deletes = 0;
  std::uint64_t unknown_replaces = 0;

  std::uint64_t applied() const noexcept {
    return adds + executions + cancels + deletes + replaces;
  }
  std::uint64_t rejected() const noexcept {
    return duplicate_adds + unknown_executions + unknown_cancels + unknown_deletes +
           unknown_replaces;
  }

  friend bool operator==(const BuildStats&, const BuildStats&) = default;
};

class BookBuilder {
 public:
  // The administrative messages change no book and count as nothing; the
  // builder just remembers what they said.

  void on_system_event(const SystemEvent& e) { system_events_.push_back(e); }

  // Directory entries name locates.
  void on_stock_directory(const StockDirectory& e) { directory_.add(e); }

  void on_trading_action(const TradingAction& e) {
    if (e.locate >= trading_states_.size()) {
      trading_states_.resize(std::size_t{e.locate} + 1, TradingState::Unknown);
    }
    trading_states_[e.locate] = e.state;
  }

  void on_add(const AddOrder& e) {
    const bool ok = market_.add(e.order_id, Order{e.price, e.shares, e.locate, e.side});
    ++(ok ? stats_.adds : stats_.duplicate_adds);
  }

  // An incoming order traded against this resting order. ITCH reports only
  // the resting side: the incoming order was never on the book, so there is
  // nothing of its own to remove.
  void on_executed(const OrderExecuted& e) {
    const bool ok = market_.reduce(e.order_id, e.shares);
    ++(ok ? stats_.executions : stats_.unknown_executions);
  }

  // Same effect on the book as on_executed. The trade happened at e.price
  // instead of the order's own price, but the shares still leave the level
  // the order was resting at, so e.price is not used here. (It matters to
  // anything that tracks trades, such as a strategy computing fills.)
  void on_executed_with_price(const OrderExecutedWithPrice& e) {
    const bool ok = market_.reduce(e.order_id, e.shares);
    ++(ok ? stats_.executions : stats_.unknown_executions);
  }

  // The owner pulled some shares back without trading. Same book effect as
  // an execution; counted separately because it means something different.
  void on_cancel(const OrderCancel& e) {
    const bool ok = market_.reduce(e.order_id, e.shares);
    ++(ok ? stats_.cancels : stats_.unknown_cancels);
  }

  void on_delete(const OrderDelete& e) {
    const bool ok = market_.remove(e.order_id);
    ++(ok ? stats_.deletes : stats_.unknown_deletes);
  }

  // The owner changed price and/or size. The message gives the new id, price
  // and shares but not the side or stock: those are inherited from the old
  // order, so it must be looked up before it is removed.
  void on_replace(const OrderReplace& e) {
    const Order* old = market_.find(e.old_order_id);
    if (old == nullptr) {
      // Without the old order we do not know the side, so there is nothing
      // correct we could add.
      ++stats_.unknown_replaces;
      return;
    }
    // Copy before remove(): `old` points into the map and dies with the entry.
    const Order replacement{e.price, e.shares, old->locate, old->side};
    market_.remove(e.old_order_id);

    if (market_.add(e.new_order_id, replacement)) {
      ++stats_.replaces;
    } else {
      ++stats_.duplicate_adds;  // the new id was already live
    }
  }

  const Market& market() const noexcept { return market_; }
  const Directory& directory() const noexcept { return directory_; }
  const BuildStats& stats() const noexcept { return stats_; }

  // The session milestones seen so far, in arrival order. A complete day has
  // all six, from StartOfMessages to EndOfMessages.
  const std::vector<SystemEvent>& system_events() const noexcept { return system_events_; }

  // Whether this stock may trade right now. Unknown until the day's first
  // trading action for it, which the exchange sends before the open.
  TradingState trading_state(StockLocate locate) const {
    return locate < trading_states_.size() ? trading_states_[locate] : TradingState::Unknown;
  }

 private:
  Market market_;
  Directory directory_;
  BuildStats stats_;
  std::vector<SystemEvent> system_events_;
  std::vector<TradingState> trading_states_;  // indexed by locate, like Market's books
};

}  // namespace itchbook
