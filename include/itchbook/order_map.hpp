// Every live order, by id: the hottest data structure in the program.
//
// Market does one thing to this map per message — look an id up, add one,
// erase one — and a day does that 280 million times. std::unordered_map
// pays a heap allocation per order and a pointer chase per lookup. This map
// is open addressing instead: one flat array of slots, an id found by
// walking forward from where its hash points. The common case is one cache
// line; a collision costs the next line over, not a jump somewhere cold.
//
// Two design choices worth naming:
//
// Backward-shift deletion, not tombstones. Every order that enters the book
// eventually leaves, so the map sees as many erases as inserts — tombstones
// would pile up until every probe walked through millions of them. Backward
// shift instead pulls later entries of the probe chain up into the hole,
// leaving the table exactly as if the erased id had never been inserted.
//
// Hashed ids, not raw ids. Nasdaq hands ids out in roughly increasing
// order, and raw keys with a regular stride can fall into lockstep with a
// power-of-two table. The mixer (splitmix64's finalizer) costs a few
// multiplies and makes the slot choice indifferent to how ids are assigned.
#pragma once

#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

#include "itchbook/messages.hpp"

namespace itchbook {

// What we remember about a live order. Widest members first: 12 bytes, no
// padding.
struct Order {
  Price price;
  Quantity shares;  // shares still resting, not the original size
  StockLocate locate;
  Side side;
};

class OrderMap {
 public:
  OrderMap() : slots_(kMinSlots) {}

  // Inserts a new order. Returns false, and changes nothing, if the id is
  // already present.
  bool insert(OrderId id, const Order& order) {
    if ((size_ + 1) * 10 > slots_.size() * 7) grow();  // keep load under 0.7
    std::size_t i = home(id);
    while (slots_[i].full) {
      if (slots_[i].id == id) return false;
      i = next(i);
    }
    slots_[i] = Slot{id, order, true};
    ++size_;
    return true;
  }

  // The live order with this id, or nullptr. The pointer is invalidated by
  // the next insert or erase.
  const Order* find(OrderId id) const {
    std::size_t i = home(id);
    while (slots_[i].full) {
      if (slots_[i].id == id) return &slots_[i].order;
      i = next(i);
    }
    return nullptr;
  }
  Order* find(OrderId id) {
    return const_cast<Order*>(std::as_const(*this).find(id));
  }

  // Erases the order `found` points at. `found` must have come from find()
  // on this map, after its last insert or erase. Taking the pointer instead
  // of the id spares a second probe walk: every caller has just done the
  // find, because it needed the order's fields to update the book.
  void erase(Order* found) {
    // The Order sits inside its Slot at a fixed offset, so the slot index
    // comes back out of the pointer.
    const auto* slot = reinterpret_cast<const Slot*>(
        reinterpret_cast<const char*>(found) - offsetof(Slot, order));
    std::size_t hole = static_cast<std::size_t>(slot - slots_.data());

    // Backward shift: walk the probe chain behind the hole, and pull up the
    // first entry whose own probe walk passes through the hole. Repeat from
    // the slot that entry vacated, until the chain ends at an empty slot.
    std::size_t j = hole;
    while (true) {
      j = next(j);
      if (!slots_[j].full) break;
      const std::size_t k = home(slots_[j].id);  // j's entry probes k..j
      const bool passes_through_hole =
          (k <= j) ? (k <= hole && hole <= j) : (hole >= k || hole <= j);
      if (passes_through_hole) {
        slots_[hole] = slots_[j];
        hole = j;
      }
    }
    slots_[hole].full = false;
    --size_;
  }

  std::size_t size() const noexcept { return size_; }

 private:
  struct Slot {
    OrderId id;
    Order order;
    bool full;  // lives in Order's tail padding, so the Slot stays 24 bytes
  };

  // Small enough that tests cross several growths; a full day grows to a
  // few million slots in about a dozen doublings, all amortized.
  static constexpr std::size_t kMinSlots = 1024;

  std::size_t home(OrderId id) const {
    std::uint64_t x = id;
    x ^= x >> 30;
    x *= 0xBF58476D1CE4E5B9ull;
    x ^= x >> 27;
    x *= 0x94D049BB133111EBull;
    x ^= x >> 31;
    return static_cast<std::size_t>(x) & (slots_.size() - 1);
  }

  std::size_t next(std::size_t i) const { return (i + 1) & (slots_.size() - 1); }

  void grow() {
    std::vector<Slot> old = std::exchange(slots_, std::vector<Slot>(slots_.size() * 2));
    for (const Slot& s : old) {
      if (!s.full) continue;
      std::size_t i = home(s.id);
      while (slots_[i].full) i = next(i);
      slots_[i] = s;
    }
  }

  std::vector<Slot> slots_;  // size is always a power of two
  std::size_t size_ = 0;
};

}  // namespace itchbook
