// Which stock each locate code refers to.
//
// ITCH names stocks two ways. Every message carries a 2-byte locate code, and
// the Stock Directory messages at the start of the day say which ticker each
// code means for that day. This class is that mapping: it remembers what the
// 'R' messages said, so a locate can be turned back into "AAPL" and a ticker
// into the code to look a book up with.
#pragma once

#include <array>
#include <cstddef>
#include <optional>
#include <string_view>
#include <vector>

#include "itchbook/messages.hpp"

namespace itchbook {

class Directory {
 public:
  // Records one Stock Directory entry. A repeated locate overwrites; the
  // exchange re-sends an entry when something about the stock changes.
  void add(const StockDirectory& e) {
    if (e.locate >= entries_.size()) entries_.resize(std::size_t{e.locate} + 1);
    Entry& entry = entries_[e.locate];
    if (entry.stock[0] == '\0') ++size_;  // first time this locate is named
    entry.stock = e.stock;
    entry.round_lot_size = e.round_lot_size;
  }

  // The ticker for a locate code, without the wire's space padding: "AAPL",
  // not "AAPL    ". Empty if no directory message has named this locate. The
  // view points into this Directory and is invalidated by the next add().
  std::string_view ticker(StockLocate locate) const {
    if (locate >= entries_.size()) return {};
    const auto& stock = entries_[locate].stock;
    std::size_t len = stock.size();
    while (len > 0 && (stock[len - 1] == ' ' || stock[len - 1] == '\0')) --len;
    return {stock.data(), len};
  }

  // The locate code for a ticker, or nullopt if the directory never named it.
  // A linear scan over ~9,000 entries: this is for tools and startup lookups,
  // not the per-message path, which already has the locate.
  std::optional<StockLocate> locate(std::string_view t) const {
    for (std::size_t i = 0; i < entries_.size(); ++i) {
      const auto l = static_cast<StockLocate>(i);
      if (!ticker(l).empty() && ticker(l) == t) return l;
    }
    return std::nullopt;
  }

  // Shares per round lot for this stock, usually 100. Zero if the locate is
  // unknown.
  Quantity round_lot_size(StockLocate locate) const {
    return locate < entries_.size() ? entries_[locate].round_lot_size : 0;
  }

  // How many stocks have been named.
  std::size_t size() const noexcept { return size_; }

 private:
  struct Entry {
    std::array<char, 8> stock{};  // '\0'-filled until a directory message lands
    Quantity round_lot_size = 0;
  };

  // Indexed directly by locate, like Market's books: locates are small
  // consecutive integers.
  std::vector<Entry> entries_;
  std::size_t size_ = 0;
};

}  // namespace itchbook
