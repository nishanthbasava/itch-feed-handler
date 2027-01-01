// The order book: which orders are resting, and how many shares are available
// at each price.
//
// Two pieces:
//   OrderBook - one stock's price levels, bids and asks. This is what a
//               strategy reads: best bid/offer and depth.
//   Market    - every live order, by id, plus one OrderBook per stock. This
//               is what the feed writes to.
//
// They are separate because ITCH splits the information that way. An add
// message says which stock, side and price an order has. Every later message
// about that order (execute, cancel, delete) carries only its id, so we must
// remember the rest ourselves. That memory is Market's order map; OrderBook
// only ever sees "N shares arrived at / left this price".
//
// Both containers here have had their performance pass: the order map is
// open addressing (order_map.hpp), and each side's price levels are one
// sorted vector (see the comment at Levels below).
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <vector>

#include "itchbook/messages.hpp"
#include "itchbook/order_map.hpp"

namespace itchbook {

// One price on one side of a book, summed over every order resting there.
struct Level {
  Price price = 0;
  // 64 bits: many 32-bit order sizes added together can exceed 32 bits.
  std::uint64_t shares = 0;
  std::uint32_t orders = 0;

  friend bool operator==(const Level&, const Level&) = default;
};

// The price levels of a single stock.
//
// This is a price-aggregated view ("market by price"): it knows the total at
// each price but not the individual orders or their place in the queue.
//
// The mutating methods assume the caller (Market) passes values consistent
// with what it added earlier. They never read past the end of a container on
// bad input, but they do not report it either; Market is where missing
// orders are detected.
class OrderBook {
 public:
  // A new order of `shares` rests at `price`.
  void add(Side side, Price price, Quantity shares) {
    if (side == Side::Buy) {
      add_to(bids_, price, shares, std::less<Price>{});
    } else {
      add_to(asks_, price, shares, std::greater<Price>{});
    }
  }

  // An order at `price` lost `shares` but is still resting.
  void reduce(Side side, Price price, Quantity shares) {
    if (side == Side::Buy) {
      take_from(bids_, price, shares, false, std::less<Price>{});
    } else {
      take_from(asks_, price, shares, false, std::greater<Price>{});
    }
  }

  // An order at `price` left the book, taking its last `shares` with it.
  void remove(Side side, Price price, Quantity shares) {
    if (side == Side::Buy) {
      take_from(bids_, price, shares, true, std::less<Price>{});
    } else {
      take_from(asks_, price, shares, true, std::greater<Price>{});
    }
  }

  // The highest price any buyer is offering, or nullopt if there are no bids.
  std::optional<Level> best_bid() const { return front_of(bids_); }

  // The lowest price any seller is asking, or nullopt if there are no asks.
  std::optional<Level> best_ask() const { return front_of(asks_); }

  std::size_t level_count(Side side) const noexcept {
    return side == Side::Buy ? bids_.size() : asks_.size();
  }

  // Calls fn(const Level&) for up to `max_levels` levels of one side, best
  // price first: bids from the highest down, asks from the lowest up.
  //
  // A callback instead of returning a std::vector, so reading depth on every
  // message costs no allocation.
  template <typename Fn>
  void for_each_level(Side side, std::size_t max_levels, Fn&& fn) const {
    if (side == Side::Buy) {
      walk(bids_, max_levels, fn);
    } else {
      walk(asks_, max_levels, fn);
    }
  }

 private:
  // One stored level: widest member first, 16 bytes exactly, so a cache
  // line holds four of them.
  struct Entry {
    std::uint64_t shares;
    Price price;
    std::uint32_t orders;
  };

  // A side's levels in one contiguous sorted vector, with the best price at
  // the BACK: bids ascending, asks descending. Real flow clusters around
  // the best price, and at the back of a vector that flow is cheap — a new
  // best is a push_back, an emptied best a pop_back, and a level near the
  // best shifts only the few entries behind it. The std::map this replaces
  // paid a node allocation per level and a pointer chase per step of every
  // lookup; here a lookup is a binary search over contiguous memory.
  //
  // Each side passes `worse`, the order of its vector: "a is further from
  // the best than b". Bids: std::less (lower buys are worse). Asks:
  // std::greater (higher sells are worse).
  using Levels = std::vector<Entry>;

  template <typename Worse>
  static Levels::iterator position_of(Levels& levels, Price price, Worse worse) {
    return std::lower_bound(
        levels.begin(), levels.end(), price,
        [worse](const Entry& e, Price p) { return worse(e.price, p); });
  }

  template <typename Worse>
  static void add_to(Levels& levels, Price price, Quantity shares, Worse worse) {
    const auto it = position_of(levels, price, worse);
    if (it != levels.end() && it->price == price) {
      it->shares += shares;
      ++it->orders;
    } else {
      levels.insert(it, Entry{shares, price, 1});
    }
  }

  template <typename Worse>
  static void take_from(Levels& levels, Price price, Quantity shares, bool order_gone,
                        Worse worse) {
    const auto it = position_of(levels, price, worse);
    if (it == levels.end() || it->price != price) return;

    it->shares -= shares < it->shares ? shares : it->shares;
    if (order_gone && it->orders > 0) --it->orders;

    // An empty level must be erased, or back() would report a best price
    // that nobody is quoting.
    if (it->orders == 0 || it->shares == 0) levels.erase(it);
  }

  static std::optional<Level> front_of(const Levels& levels) {
    if (levels.empty()) return std::nullopt;
    const Entry& e = levels.back();
    return Level{e.price, e.shares, e.orders};
  }

  template <typename Fn>
  static void walk(const Levels& levels, std::size_t max_levels, Fn& fn) {
    std::size_t n = 0;
    for (auto it = levels.rbegin(); it != levels.rend() && n < max_levels; ++it, ++n) {
      fn(Level{it->price, it->shares, it->orders});
    }
  }

  Levels bids_;
  Levels asks_;
};

// Every live order in the market, and the book of every stock.
//
// One order map for the whole market, not one per stock, because order ids
// are unique across all stocks for the day and most messages identify an
// order by id alone.
class Market {
 public:
  // A new order rests on its stock's book. Returns false, and changes
  // nothing, if the id is already live.
  bool add(OrderId id, const Order& order) {
    if (!orders_.insert(id, order)) return false;
    book_for(order.locate).add(order.side, order.price, order.shares);
    return true;
  }

  // Takes `shares` off a live order. If that is all it has left (or more),
  // the order is removed. Returns false if the id is not live.
  bool reduce(OrderId id, Quantity shares) {
    Order* o = orders_.find(id);
    if (o == nullptr) return false;

    if (shares >= o->shares) {
      books_[o->locate].remove(o->side, o->price, o->shares);
      orders_.erase(o);
    } else {
      books_[o->locate].reduce(o->side, o->price, shares);
      o->shares -= shares;
    }
    return true;
  }

  // Removes a live order entirely. Returns false if the id is not live.
  bool remove(OrderId id) {
    Order* o = orders_.find(id);
    if (o == nullptr) return false;

    books_[o->locate].remove(o->side, o->price, o->shares);
    orders_.erase(o);
    return true;
  }

  // The live order with this id, or nullptr. The pointer is invalidated by
  // the next call that changes the market.
  const Order* find(OrderId id) const { return orders_.find(id); }

  // The book for a stock. A stock that has never had an order has an empty
  // book, so callers need no special case for it.
  const OrderBook& book(StockLocate locate) const {
    static const OrderBook empty;
    return locate < books_.size() ? books_[locate] : empty;
  }

  std::size_t order_count() const noexcept { return orders_.size(); }

 private:
  OrderBook& book_for(StockLocate locate) {
    if (locate >= books_.size()) books_.resize(std::size_t{locate} + 1);
    return books_[locate];
  }

  OrderMap orders_;
  // Indexed directly by stock locate. Locates are small consecutive integers
  // (about 9,000 stocks), so a vector lookup beats hashing.
  std::vector<OrderBook> books_;
};

}  // namespace itchbook
