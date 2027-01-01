// The strategy: mean reversion against an EMA, fills priced at the touch.
//
// One function advances one backtest by one bar. The CPU backtester calls
// it in a loop; the CUDA backtester calls the same function from a kernel,
// which is the point: a single definition of the strategy, so "the GPU
// gets the same answer as the CPU" is a meaningful test and not a hope.
// ITCHBOOK_HD marks it callable from both sides; without nvcc it expands
// to nothing.
//
// Three choices made for the thread-per-backtest design:
//
//   An EMA, not a windowed mean. A window needs W prices of memory per
//   backtest; an EMA needs one number. State is 32 bytes total, which on
//   a GPU lives in registers.
//
//   Integer arithmetic only. Floating point is not guaranteed to round
//   identically across compilers and GPUs; integers are. Prices stay in
//   ITCH's 1e-4 dollar units, the EMA carries 16 extra fraction bits.
//
//   Fills at the touch. Buys pay the ask, sells hit the bid, so every
//   round trip pays the real spread from the real book — the cost most
//   toy backtests forget.
#pragma once

#include <cstdint>

#include "itchbook/bars.hpp"

#if defined(__CUDACC__)
#define ITCHBOOK_HD __host__ __device__
#else
#define ITCHBOOK_HD
#endif

namespace itchbook {

// Prices in Q16: the integer price shifted left 16 bits, so the EMA can
// hold fractions of a tick without floating point.
using PriceQ = std::int64_t;
inline constexpr PriceQ kTickQ = PriceQ{100} << 16;  // one cent, in Q16 units

inline constexpr std::int32_t kTradeShares = 100;  // every fill is one round lot

// One point of the sweep. ema_divisor sets the EMA's speed (the classic
// period is about 2*divisor - 1 bars); entry and exit are how far below
// (above) the EMA the mid must fall (revert) in cents. entry > exit >= 0,
// divisor >= 1: the sweep generator only produces such points.
struct StrategyParams {
  std::int32_t ema_divisor;
  std::int32_t entry_ticks;
  std::int32_t exit_ticks;

  friend bool operator==(const StrategyParams&, const StrategyParams&) = default;
};

// Everything one running backtest remembers. 32 bytes, trivially copyable.
struct StrategyState {
  PriceQ ema = -1;            // -1: no two-sided bar seen yet
  std::int64_t cash = 0;      // in 1e-4 dollar units; P&L once flat
  std::int32_t position = 0;  // signed shares
  std::uint32_t trades = 0;   // fills, including the forced close
  Price last_bid = 0;         // the most recent real touch, for the close
  Price last_ask = 0;
};

namespace detail {
ITCHBOOK_HD inline void fill(StrategyState& s, std::int32_t shares, Price price) {
  s.cash -= std::int64_t{shares} * price;  // buying costs cash, selling returns it
  s.position += shares;
  ++s.trades;
}
}  // namespace detail

// Advances one backtest by one bar.
ITCHBOOK_HD inline void strategy_step(const StrategyParams& p, const Bar& bar,
                                      StrategyState& s) {
  if (bar.bid_price == 0 || bar.ask_price == 0) return;  // no two-sided market
  s.last_bid = bar.bid_price;
  s.last_ask = bar.ask_price;

  const PriceQ mid = (PriceQ{bar.bid_price} + PriceQ{bar.ask_price}) << 15;  // average, in Q16
  if (s.ema < 0) {
    s.ema = mid;  // warm up on the first real bar; no trading against nothing
    return;
  }
  s.ema += (mid - s.ema) / p.ema_divisor;

  const PriceQ entry_band = PriceQ{p.entry_ticks} * kTickQ;
  const PriceQ exit_band = PriceQ{p.exit_ticks} * kTickQ;

  if (s.position == 0) {
    if (mid <= s.ema - entry_band) {
      detail::fill(s, kTradeShares, bar.ask_price);  // cheap: buy at the ask
    } else if (mid >= s.ema + entry_band) {
      detail::fill(s, -kTradeShares, bar.bid_price);  // rich: sell at the bid
    }
  } else if (s.position > 0) {
    if (mid >= s.ema - exit_band) detail::fill(s, -s.position, bar.bid_price);
  } else {
    if (mid <= s.ema + exit_band) detail::fill(s, -s.position, bar.ask_price);
  }
}

// Closes any open position at the last real touch. After this, cash is the
// day's P&L in 1e-4 dollar units.
ITCHBOOK_HD inline void strategy_close(StrategyState& s) {
  if (s.position > 0) {
    detail::fill(s, -s.position, s.last_bid);
  } else if (s.position < 0) {
    detail::fill(s, -s.position, s.last_ask);
  }
}

}  // namespace itchbook
