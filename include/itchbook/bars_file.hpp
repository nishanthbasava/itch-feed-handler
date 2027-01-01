// The bar file: a day of sampled books, laid out for reading as memory.
//
//   | header (32) | stock entries (12 each) | bars, stock-major |
//
// Every stock has the same number of bars, so stock i's series starts at
// bar i * bars_per_stock and an (i, t) lookup is one multiply. The bars
// are whole Bar structs, not per-field columns, on purpose: the consumers
// walk one stock's series forward in time (and the planned GPU kernel has
// every thread of a warp reading the *same* bar, which broadcasts), so
// what pays is consecutive bars being contiguous, not consecutive prices.
//
// Numbers are native-endian and the structs are raw memory: this is a
// local cache built from a capture, not an interchange format. The magic
// is checked on open; a file from a foreign machine that differs would
// also fail its size arithmetic almost surely, and garbage bars cannot
// crash anything — they are just numbers.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "itchbook/bars.hpp"
#include "itchbook/file_reader.hpp"
#include "itchbook/messages.hpp"

namespace itchbook {

inline constexpr std::array<char, 8> kBarsMagic = {'I', 'T', 'C', 'H', 'B', 'A', 'R', '1'};

struct BarsHeader {
  std::array<char, 8> magic;
  std::uint64_t interval_ns;
  std::uint64_t session_start_ns;  // the first bar opens here
  std::uint32_t bars_per_stock;
  std::uint32_t stock_count;
};
static_assert(sizeof(BarsHeader) == 32);

struct BarsStock {
  std::array<char, 8> ticker;  // space-padded, as the directory gave it
  StockLocate locate;
  std::uint16_t pad;
};
static_assert(sizeof(BarsStock) == 12);

// One stock's series, ready to be written.
struct StockSeries {
  std::array<char, 8> ticker;
  StockLocate locate;
  const std::vector<Bar>* bars;
};

// Writes the whole file in one pass. Every series must have exactly
// bars_per_stock bars; anything else is a caller bug, reported loudly.
inline void write_bars_file(const std::string& path, std::uint64_t interval_ns,
                            std::uint64_t session_start_ns, std::uint32_t bars_per_stock,
                            std::span<const StockSeries> stocks) {
  BarsHeader header{kBarsMagic, interval_ns, session_start_ns, bars_per_stock,
                    static_cast<std::uint32_t>(stocks.size())};

  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  if (!out) throw std::runtime_error("cannot write " + path);
  out.write(reinterpret_cast<const char*>(&header), sizeof(header));
  for (const StockSeries& s : stocks) {
    const BarsStock entry{s.ticker, s.locate, 0};
    out.write(reinterpret_cast<const char*>(&entry), sizeof(entry));
  }
  for (const StockSeries& s : stocks) {
    if (s.bars->size() != bars_per_stock) {
      throw std::runtime_error("series has the wrong number of bars");
    }
    out.write(reinterpret_cast<const char*>(s.bars->data()),
              static_cast<std::streamsize>(s.bars->size() * sizeof(Bar)));
  }
  if (!out) throw std::runtime_error("short write to " + path);
}

// Maps a bar file and hands out views into it. The file stays mapped for
// as long as this object lives; the spans point straight at it.
class BarsFile {
 public:
  explicit BarsFile(const std::string& path) : file_(path) {
    const std::span<const std::uint8_t> bytes = file_.bytes();
    if (bytes.size() < sizeof(BarsHeader)) throw std::runtime_error(path + ": not a bar file");
    std::memcpy(&header_, bytes.data(), sizeof(header_));
    if (header_.magic != kBarsMagic) throw std::runtime_error(path + ": not a bar file");

    const std::size_t want =
        sizeof(BarsHeader) + std::size_t{header_.stock_count} * sizeof(BarsStock) +
        std::size_t{header_.stock_count} * header_.bars_per_stock * sizeof(Bar);
    if (bytes.size() != want) throw std::runtime_error(path + ": truncated bar file");

    stocks_ = reinterpret_cast<const BarsStock*>(bytes.data() + sizeof(BarsHeader));
    bars_ = reinterpret_cast<const Bar*>(bytes.data() + sizeof(BarsHeader) +
                                         std::size_t{header_.stock_count} * sizeof(BarsStock));
  }

  std::uint64_t interval_ns() const noexcept { return header_.interval_ns; }
  std::uint64_t session_start_ns() const noexcept { return header_.session_start_ns; }
  std::uint32_t bars_per_stock() const noexcept { return header_.bars_per_stock; }
  std::uint32_t stock_count() const noexcept { return header_.stock_count; }

  // The i-th stock of the file, in file order (not by locate).
  std::string_view ticker(std::uint32_t i) const {
    const auto& t = stocks_[i].ticker;
    std::size_t len = t.size();
    while (len > 0 && t[len - 1] == ' ') --len;
    return {t.data(), len};
  }
  StockLocate locate(std::uint32_t i) const { return stocks_[i].locate; }

  std::span<const Bar> bars(std::uint32_t i) const {
    return {bars_ + std::size_t{i} * header_.bars_per_stock, header_.bars_per_stock};
  }

 private:
  MappedFile file_;
  BarsHeader header_{};
  const BarsStock* stocks_ = nullptr;
  const Bar* bars_ = nullptr;
};

}  // namespace itchbook
