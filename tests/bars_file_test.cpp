#include "itchbook/bars_file.hpp"

#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <system_error>
#include <vector>

#include <unistd.h>

using namespace itchbook;

namespace {

std::array<char, 8> ticker(const char* name) {
  std::array<char, 8> t;
  t.fill(' ');
  for (std::size_t i = 0; name[i] != '\0'; ++i) t[i] = name[i];
  return t;
}

// A path in the temp directory that removes itself when the test ends.
class TempPath {
 public:
  TempPath()
      : path_(std::filesystem::temp_directory_path() /
              ("itchbook_bars_" + std::to_string(::getpid()) + "_" + std::to_string(counter_++))) {}
  ~TempPath() {
    std::error_code ignored;
    std::filesystem::remove(path_, ignored);
  }
  std::string str() const { return path_.string(); }

 private:
  static inline int counter_ = 0;
  std::filesystem::path path_;
};

}  // namespace

TEST(BarsFile, RoundTripsEverythingItWasGiven) {
  const std::vector<Bar> aapl = {{1000, 1010, 100, 200}, {1001, 1011, 150, 250}};
  const std::vector<Bar> msft = {{5000, 5050, 10, 20}, {5001, 5051, 11, 21}};
  const std::vector<StockSeries> stocks = {{ticker("AAPL"), 7, &aapl}, {ticker("MSFT"), 9, &msft}};

  const TempPath path;
  write_bars_file(path.str(), 1'000'000'000, kMarketOpenNs, 2, stocks);

  const BarsFile file(path.str());
  EXPECT_EQ(file.interval_ns(), 1'000'000'000u);
  EXPECT_EQ(file.session_start_ns(), kMarketOpenNs);
  EXPECT_EQ(file.bars_per_stock(), 2u);
  ASSERT_EQ(file.stock_count(), 2u);

  EXPECT_EQ(file.ticker(0), "AAPL");
  EXPECT_EQ(file.locate(0), 7);
  EXPECT_EQ(file.ticker(1), "MSFT");
  EXPECT_EQ(file.locate(1), 9);

  ASSERT_EQ(file.bars(0).size(), 2u);
  EXPECT_EQ(file.bars(0)[1], (Bar{1001, 1011, 150, 250}));
  EXPECT_EQ(file.bars(1)[0], (Bar{5000, 5050, 10, 20}));
}

TEST(BarsFile, AnEmptyMarketIsAValidFile) {
  const TempPath path;
  write_bars_file(path.str(), 1'000'000'000, kMarketOpenNs, 0, {});

  const BarsFile file(path.str());
  EXPECT_EQ(file.stock_count(), 0u);
}

TEST(BarsFile, ASeriesOfTheWrongLengthIsACallerBug) {
  const std::vector<Bar> one_bar = {{1000, 1010, 100, 200}};
  const std::vector<StockSeries> stocks = {{ticker("AAPL"), 7, &one_bar}};

  const TempPath path;
  EXPECT_THROW(write_bars_file(path.str(), 1'000'000'000, kMarketOpenNs, 2, stocks),
               std::runtime_error);
}

TEST(BarsFile, TheWrongMagicIsRejected) {
  const TempPath path;
  std::ofstream(path.str(), std::ios::binary) << "this is not a bar file at all, not even close";
  EXPECT_THROW(BarsFile{path.str()}, std::runtime_error);
}

TEST(BarsFile, ATruncatedFileIsRejected) {
  const std::vector<Bar> aapl = {{1000, 1010, 100, 200}, {1001, 1011, 150, 250}};
  const std::vector<StockSeries> stocks = {{ticker("AAPL"), 7, &aapl}};
  const TempPath path;
  write_bars_file(path.str(), 1'000'000'000, kMarketOpenNs, 2, stocks);

  std::filesystem::resize_file(path.str(),
                               std::filesystem::file_size(path.str()) - sizeof(Bar));
  EXPECT_THROW(BarsFile{path.str()}, std::runtime_error);
}

TEST(BarsFile, ARuntFileIsRejected) {
  const TempPath path;
  std::ofstream(path.str(), std::ios::binary) << "ITCH";
  EXPECT_THROW(BarsFile{path.str()}, std::runtime_error);
}
