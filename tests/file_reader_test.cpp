#include "itchbook/file_reader.hpp"

#include <gtest/gtest.h>

#include <unistd.h>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

using namespace itchbook;

namespace {

using Bytes = std::vector<std::uint8_t>;

void put_be(Bytes& out, std::uint64_t v, int width) {
  for (int i = width - 1; i >= 0; --i) out.push_back(static_cast<std::uint8_t>(v >> (8 * i)));
}

// An Order Delete ('D', 19 bytes) for the given order id, without framing.
Bytes delete_message(std::uint64_t order_id) {
  Bytes m;
  m.push_back('D');
  put_be(m, 1, 2);         // locate
  put_be(m, 0, 2);         // tracking number
  put_be(m, 1'000, 6);     // timestamp
  put_be(m, order_id, 8);
  return m;
}

// Appends `message` to `file` with the 2-byte length prefix in front.
void frame(Bytes& file, const Bytes& message) {
  put_be(file, message.size(), 2);
  file.insert(file.end(), message.begin(), message.end());
}

struct Recorder {
  std::vector<std::uint64_t> deleted;
  void on_system_event(const SystemEvent&) {}
  void on_stock_directory(const StockDirectory&) {}
  void on_trading_action(const TradingAction&) {}
  void on_add(const AddOrder&) {}
  void on_executed(const OrderExecuted&) {}
  void on_executed_with_price(const OrderExecutedWithPrice&) {}
  void on_cancel(const OrderCancel&) {}
  void on_delete(const OrderDelete& e) { deleted.push_back(e.order_id); }
  void on_replace(const OrderReplace&) {}
};

// A file in the temp directory that removes itself when the test ends.
class TempFile {
 public:
  explicit TempFile(const Bytes& contents)
      : path_(std::filesystem::temp_directory_path() /
              ("itchbook_test_" + std::to_string(::getpid()) + "_" + std::to_string(counter_++))) {
    std::ofstream out(path_, std::ios::binary);
    out.write(reinterpret_cast<const char*>(contents.data()),
              static_cast<std::streamsize>(contents.size()));
  }
  ~TempFile() {
    std::error_code ignored;
    std::filesystem::remove(path_, ignored);
  }
  std::string path() const { return path_.string(); }

 private:
  static inline int counter_ = 0;
  std::filesystem::path path_;
};

}  // namespace

TEST(ForEachMessage, EmptyBufferIsComplete) {
  Recorder r;
  const ReadStats s = for_each_message({}, r);
  EXPECT_EQ(s.messages, 0u);
  EXPECT_EQ(s.bytes_consumed, 0u);
  EXPECT_TRUE(s.complete);
}

TEST(ForEachMessage, WalksEveryFramedMessageInOrder) {
  Bytes file;
  frame(file, delete_message(10));
  frame(file, delete_message(11));
  frame(file, delete_message(12));
  Recorder r;
  const ReadStats s = for_each_message(file, r);
  EXPECT_EQ(s.messages, 3u);
  EXPECT_EQ(s.unparsed, 0u);
  EXPECT_EQ(s.bytes_consumed, file.size());
  EXPECT_TRUE(s.complete);
  EXPECT_EQ(r.deleted, (std::vector<std::uint64_t>{10, 11, 12}));
}

// The length prefix lets the reader step over a message the parser rejects
// and keep going, instead of losing the rest of the file.
TEST(ForEachMessage, UnknownTypeIsCountedAndSkipped) {
  Bytes file;
  frame(file, delete_message(10));
  frame(file, Bytes{'Z', 1, 2, 3, 4});
  frame(file, delete_message(12));
  Recorder r;
  const ReadStats s = for_each_message(file, r);
  EXPECT_EQ(s.messages, 2u);
  EXPECT_EQ(s.unparsed, 1u);
  EXPECT_TRUE(s.complete);
  EXPECT_EQ(r.deleted, (std::vector<std::uint64_t>{10, 12}));
}

// The frame says 10 bytes but a Delete needs 19. The parser must refuse it
// instead of reading into the next message.
TEST(ForEachMessage, FrameShorterThanItsMessageTypeIsUnparsed) {
  Bytes file;
  Bytes cut = delete_message(10);
  cut.resize(10);
  frame(file, cut);
  frame(file, delete_message(12));
  Recorder r;
  const ReadStats s = for_each_message(file, r);
  EXPECT_EQ(s.messages, 1u);
  EXPECT_EQ(s.unparsed, 1u);
  EXPECT_EQ(r.deleted, (std::vector<std::uint64_t>{12}));
}

// A download that stopped partway: the last message is missing bytes.
TEST(ForEachMessage, TruncatedFinalMessageIsNotComplete) {
  Bytes file;
  frame(file, delete_message(10));
  const std::size_t boundary = file.size();
  frame(file, delete_message(11));
  file.resize(file.size() - 5);
  Recorder r;
  const ReadStats s = for_each_message(file, r);
  EXPECT_EQ(s.messages, 1u);
  EXPECT_EQ(s.bytes_consumed, boundary);
  EXPECT_FALSE(s.complete);
  EXPECT_EQ(r.deleted, (std::vector<std::uint64_t>{10}));
}

// One stray byte is not even a full length prefix.
TEST(ForEachMessage, LoneTrailingByteIsNotComplete) {
  Bytes file;
  frame(file, delete_message(10));
  file.push_back(0x00);
  Recorder r;
  const ReadStats s = for_each_message(file, r);
  EXPECT_EQ(s.messages, 1u);
  EXPECT_FALSE(s.complete);
}

TEST(MappedFile, ExposesTheFileContents) {
  Bytes file;
  frame(file, delete_message(10));
  frame(file, delete_message(11));
  const TempFile tmp(file);

  const MappedFile mapped(tmp.path());
  ASSERT_EQ(mapped.bytes().size(), file.size());
  EXPECT_TRUE(std::equal(file.begin(), file.end(), mapped.bytes().begin()));

  Recorder r;
  const ReadStats s = for_each_message(mapped.bytes(), r);
  EXPECT_EQ(s.messages, 2u);
  EXPECT_TRUE(s.complete);
}

TEST(MappedFile, EmptyFileIsAnEmptyView) {
  const TempFile tmp(Bytes{});
  const MappedFile mapped(tmp.path());
  EXPECT_TRUE(mapped.bytes().empty());
}

TEST(MappedFile, MissingFileThrows) {
  EXPECT_THROW(MappedFile("/no/such/dir/itchbook_missing_file"), std::system_error);
}

// After a move, only the new object owns the mapping. If both unmapped it,
// AddressSanitizer or the kernel would complain on the second munmap.
TEST(MappedFile, MoveTransfersOwnership) {
  Bytes file;
  frame(file, delete_message(10));
  const TempFile tmp(file);

  MappedFile a(tmp.path());
  const MappedFile b(std::move(a));
  EXPECT_TRUE(a.bytes().empty());  // NOLINT(bugprone-use-after-move): checking the moved-from state
  EXPECT_EQ(b.bytes().size(), file.size());
}
