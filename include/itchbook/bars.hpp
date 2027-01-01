// Samples each stock's best bid and offer into fixed-interval bars.
//
// The feed is events; research wants a grid. A bar is the state of a
// stock's top of book at the end of one interval — sample-and-hold, so a
// stock that goes quiet keeps its last quote, the way a trader's screen
// would. Every stock gets the same number of bars covering the same
// session, which is what makes the file trivially indexable and, later,
// what lets a GPU thread find its bar with one multiply.
//
// BarSampler is a BboTap listener: feed a day through
// BboTap<BarSampler> and it builds every stock's series as the BBO
// changes arrive, then finish() pads each series out to the close.
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <vector>

#include "itchbook/bbo_tap.hpp"
#include "itchbook/messages.hpp"

namespace itchbook {

// One interval's closing top of book. A zero price means that side had no
// quote. 16 bytes, no padding: four of these fill a cache line, and the
// backtester reads them as raw memory.
struct Bar {
  Price bid_price;
  Price ask_price;
  std::uint32_t bid_shares;
  std::uint32_t ask_shares;

  friend bool operator==(const Bar&, const Bar&) = default;
};

// Nasdaq market hours, as nanoseconds since midnight.
inline constexpr Timestamp kMarketOpenNs = 34'200'000'000'000;   // 09:30
inline constexpr Timestamp kMarketCloseNs = 57'600'000'000'000;  // 16:00

class BarSampler {
 public:
  BarSampler(Timestamp session_start = kMarketOpenNs, Timestamp session_end = kMarketCloseNs,
             Timestamp interval = 1'000'000'000)
      : first_(session_start),
        interval_(interval),
        bars_per_stock_((session_end - session_start) / interval) {}

  // A top-of-book change. Quotes before the session set the state the
  // first bar opens with; changes after the close no longer matter.
  void on_bbo(const Bbo& b) {
    Series& s = series_for(b.locate);
    s.seen = true;
    // Bars whose close has passed are settled by the *previous* state: a
    // change at exactly a bar's close belongs to the next bar.
    emit_until(s, b.timestamp);
    s.held = Bar{
        b.bid ? b.bid->price : 0,
        b.ask ? b.ask->price : 0,
        b.bid ? clamp32(b.bid->shares) : 0,
        b.ask ? clamp32(b.ask->shares) : 0,
    };
  }

  // Pads every stock that ever quoted out to the full session.
  void finish() {
    for (Series& s : stocks_) {
      if (s.seen) emit_until(s, std::numeric_limits<Timestamp>::max());
    }
  }

  std::size_t bars_per_stock() const noexcept { return bars_per_stock_; }

  // The finished series of a stock, empty if it never quoted. Valid after
  // finish().
  const std::vector<Bar>& series(StockLocate locate) const {
    static const std::vector<Bar> empty;
    return locate < stocks_.size() ? stocks_[locate].bars : empty;
  }

  std::size_t highest_locate() const noexcept {
    return stocks_.empty() ? 0 : stocks_.size() - 1;
  }

 private:
  struct Series {
    std::vector<Bar> bars;
    Bar held{};  // the BBO right now, waiting for bar closes to pass
    bool seen = false;
  };

  static std::uint32_t clamp32(std::uint64_t shares) {
    return static_cast<std::uint32_t>(
        std::min<std::uint64_t>(shares, std::numeric_limits<std::uint32_t>::max()));
  }

  Series& series_for(StockLocate locate) {
    if (locate >= stocks_.size()) stocks_.resize(std::size_t{locate} + 1);
    return stocks_[locate];
  }

  void emit_until(Series& s, Timestamp t) {
    // Bar i closes at first_ + (i+1) * interval_.
    while (s.bars.size() < bars_per_stock_ &&
           first_ + (s.bars.size() + 1) * interval_ <= t) {
      s.bars.push_back(s.held);
    }
  }

  Timestamp first_;
  Timestamp interval_;
  std::size_t bars_per_stock_;
  std::vector<Series> stocks_;  // indexed by locate, like Market's books
};

}  // namespace itchbook
