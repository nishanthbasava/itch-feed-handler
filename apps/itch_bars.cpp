// Turns an ITCH 5.0 capture into a bar file: every stock's best bid and
// offer, sampled at a fixed interval across market hours.
//
//   itch_bars data/07302019.NASDAQ_ITCH50 data/07302019.bars [interval-ms]
//
// The bar file is what the backtester reads; building it replays the whole
// day once, so the slow part happens here and never again.
//
// Exit status: 0 on success, 1 if the capture failed its replay checks,
// 2 if a file could not be read or written.
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

#include "itchbook/bars.hpp"
#include "itchbook/bars_file.hpp"
#include "itchbook/bbo_tap.hpp"
#include "itchbook/file_reader.hpp"

int main(int argc, char** argv) {
  if (argc < 3 || argc > 4) {
    std::cerr << "usage: " << argv[0] << " <ITCH 5.0 file> <bar file out> [interval-ms]\n";
    return 2;
  }
  const std::uint64_t interval_ns = (argc == 4 ? std::stoull(argv[3]) : 1000) * 1'000'000ull;

  try {
    const itchbook::MappedFile file(argv[1]);
    itchbook::BarSampler sampler(itchbook::kMarketOpenNs, itchbook::kMarketCloseNs, interval_ns);
    itchbook::BboTap<itchbook::BarSampler> tap(sampler);
    const itchbook::ReadStats read = itchbook::for_each_message(file.bytes(), tap);
    sampler.finish();

    if (!read.complete || read.unparsed != 0 || tap.builder().stats().rejected() != 0) {
      std::cerr << "error: the capture did not replay cleanly; run itch_replay on it\n";
      return 1;
    }

    // Stocks in locate order. A stock the directory never named keeps an
    // empty ticker; its bars are still real.
    std::vector<itchbook::StockSeries> stocks;
    for (std::size_t locate = 0; locate <= sampler.highest_locate(); ++locate) {
      const auto& bars = sampler.series(static_cast<itchbook::StockLocate>(locate));
      if (bars.empty()) continue;
      std::array<char, 8> ticker;
      ticker.fill(' ');
      const std::string_view name =
          tap.builder().directory().ticker(static_cast<itchbook::StockLocate>(locate));
      std::copy(name.begin(), name.end(), ticker.begin());
      stocks.push_back({ticker, static_cast<itchbook::StockLocate>(locate), &bars});
    }

    itchbook::write_bars_file(argv[2], interval_ns, itchbook::kMarketOpenNs,
                              static_cast<std::uint32_t>(sampler.bars_per_stock()), stocks);

    std::cout << stocks.size() << " stocks x " << sampler.bars_per_stock() << " bars -> "
              << argv[2] << '\n';
    return EXIT_SUCCESS;
  } catch (const std::exception& e) {
    std::cerr << "error: " << e.what() << '\n';
    return 2;
  }
}
