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
// The containers are the simple ones (std::unordered_map, std::map). They
// allocate a node per entry and chase pointers, which is slow, but they are
// obviously correct. A later pass replaces them behind the same interface,
// with these tests as the safety net.
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <unordered_map>
#include <vector>

#include "itchbook/messages.hpp"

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
      add_to(bids_, price, shares);
    } else {
      add_to(asks_, price, shares);
    }
  }

  // An order at `price` lost `shares` but is still resting.
  void reduce(Side side, Price price, Quantity shares) {
    if (side == Side::Buy) {
      take_from(bids_, price, shares, false);
    } else {
      take_from(asks_, price, shares, false);
    }
  }

  // An order at `price` left the book, taking its last `shares` with it.
  void remove(Side side, Price price, Quantity shares) {
    if (side == Side::Buy) {
      take_from(bids_, price, shares, true);
    } else {
      take_from(asks_, price, shares, true);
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
  struct Totals {
    std::uint64_t shares = 0;
    std::uint32_t orders = 0;
  };

  // std::map keeps its keys sorted, so begin() is always the best price as
  // long as each side sorts the right way round: bids descending (the best
  // bid is the highest), asks ascending (the best ask is the lowest).
  using Bids = std::map<Price, Totals, std::greater<Price>>;
  using Asks = std::map<Price, Totals>;

  // Bids and Asks are different types because of the comparator, so the
  // shared logic is written once as templates.
  template <typename Levels>
  static void add_to(Levels& levels, Price price, Quantity shares) {
    Totals& t = levels[price];  // creates an empty level if this price is new
    t.shares += shares;
    ++t.orders;
  }

  template <typename Levels>
  static void take_from(Levels& levels, Price price, Quantity shares, bool order_gone) {
    const auto it = levels.find(price);
    if (it == levels.end()) return;

    Totals& t = it->second;
    t.shares -= shares < t.shares ? shares : t.shares;
    if (order_gone && t.orders > 0) --t.orders;

    // An empty level must be erased, or begin() would report a best price
    // that nobody is quoting.
    if (t.orders == 0 || t.shares == 0) levels.erase(it);
  }

  template <typename Levels>
  static std::optional<Level> front_of(const Levels& levels) {
    if (levels.empty()) return std::nullopt;
    const auto& [price, t] = *levels.begin();
    return Level{price, t.shares, t.orders};
  }

  template <typename Levels, typename Fn>
  static void walk(const Levels& levels, std::size_t max_levels, Fn& fn) {
    std::size_t n = 0;
    for (auto it = levels.begin(); it != levels.end() && n < max_levels; ++it, ++n) {
      fn(Level{it->first, it->second.shares, it->second.orders});
    }
  }

  Bids bids_;
  Asks asks_;
};

// What we remember about a live order. Widest members first: 12 bytes, no
// padding.
struct Order {
  Price price;
  Quantity shares;  // shares still resting, not the original size
  StockLocate locate;
  Side side;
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
    if (!orders_.try_emplace(id, order).second) return false;
    book_for(order.locate).add(order.side, order.price, order.shares);
    return true;
  }

  // Takes `shares` off a live order. If that is all it has left (or more),
  // the order is removed. Returns false if the id is not live.
  bool reduce(OrderId id, Quantity shares) {
    const auto it = orders_.find(id);
    if (it == orders_.end()) return false;

    Order& o = it->second;
    if (shares >= o.shares) {
      books_[o.locate].remove(o.side, o.price, o.shares);
      orders_.erase(it);
    } else {
      books_[o.locate].reduce(o.side, o.price, shares);
      o.shares -= shares;
    }
    return true;
  }

  // Removes a live order entirely. Returns false if the id is not live.
  bool remove(OrderId id) {
    const auto it = orders_.find(id);
    if (it == orders_.end()) return false;

    const Order& o = it->second;
    books_[o.locate].remove(o.side, o.price, o.shares);
    orders_.erase(it);
    return true;
  }

  // The live order with this id, or nullptr. The pointer is invalidated by
  // the next call that changes the market.
  const Order* find(OrderId id) const {
    const auto it = orders_.find(id);
    return it == orders_.end() ? nullptr : &it->second;
  }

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

  std::unordered_map<OrderId, Order> orders_;
  // Indexed directly by stock locate. Locates are small consecutive integers
  // (about 9,000 stocks), so a vector lookup beats hashing.
  std::vector<OrderBook> books_;
};

}  // namespace itchbook
