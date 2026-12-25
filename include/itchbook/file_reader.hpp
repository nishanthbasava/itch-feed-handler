// Reads a Nasdaq ITCH 5.0 capture file and feeds every message to a handler.
//
// Two pieces:
//   MappedFile        - makes a file's bytes readable as plain memory (mmap).
//   for_each_message  - walks the framing and calls parse_message on each one.
//
// They are separate so the framing loop can be tested on an in-memory buffer
// without touching the disk.
#pragma once

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <system_error>
#include <utility>

#include "itchbook/endian.hpp"
#include "itchbook/parser.hpp"

namespace itchbook {

// A read-only view of a whole file, mapped into our address space.
//
// With read(), the kernel copies file bytes into a buffer we own, one chunk
// at a time. With mmap(), the kernel instead makes the file's pages appear
// directly in our memory: no copy, no buffer management, and `p + offset`
// is all it takes to look at any byte. The pages are loaded from disk the
// first time each one is touched.
//
// This is an RAII type: the constructor acquires the mapping and the
// destructor releases it, so it cannot leak. It can be moved but not copied,
// because two objects must not both unmap the same memory.
class MappedFile {
 public:
  explicit MappedFile(const std::string& path) {
    const int fd = ::open(path.c_str(), O_RDONLY);
    if (fd < 0) throw std::system_error(errno, std::generic_category(), "open " + path);

    struct stat st {};
    if (::fstat(fd, &st) != 0) {
      const int err = errno;
      ::close(fd);
      throw std::system_error(err, std::generic_category(), "fstat " + path);
    }
    size_ = static_cast<std::size_t>(st.st_size);

    // mmap rejects a length of 0, so an empty file is just an empty view.
    if (size_ > 0) {
      void* addr = ::mmap(nullptr, size_, PROT_READ, MAP_PRIVATE, fd, 0);
      if (addr == MAP_FAILED) {
        const int err = errno;
        ::close(fd);
        throw std::system_error(err, std::generic_category(), "mmap " + path);
      }
      data_ = static_cast<const std::uint8_t*>(addr);
      // We read front to back exactly once. Telling the kernel lets it read
      // ahead aggressively and drop pages behind us.
      ::madvise(addr, size_, MADV_SEQUENTIAL);
    }

    // The mapping stays valid after the descriptor is closed.
    ::close(fd);
  }

  ~MappedFile() { reset(); }

  MappedFile(const MappedFile&) = delete;
  MappedFile& operator=(const MappedFile&) = delete;

  MappedFile(MappedFile&& other) noexcept
      : data_(std::exchange(other.data_, nullptr)), size_(std::exchange(other.size_, 0)) {}

  MappedFile& operator=(MappedFile&& other) noexcept {
    if (this != &other) {
      reset();
      data_ = std::exchange(other.data_, nullptr);
      size_ = std::exchange(other.size_, 0);
    }
    return *this;
  }

  std::span<const std::uint8_t> bytes() const noexcept { return {data_, size_}; }

 private:
  void reset() noexcept {
    if (data_ != nullptr) ::munmap(const_cast<std::uint8_t*>(data_), size_);
    data_ = nullptr;
    size_ = 0;
  }

  const std::uint8_t* data_ = nullptr;
  std::size_t size_ = 0;
};

// What a walk over a buffer found.
struct ReadStats {
  std::uint64_t messages = 0;  // decoded or deliberately skipped by the parser
  std::uint64_t unparsed = 0;  // framed correctly, but the parser rejected them
  std::size_t bytes_consumed = 0;
  // True when the buffer ended exactly on a message boundary. False means the
  // last message was cut off (for example, a partial download).
  bool complete = false;
};

// Walks a buffer in Nasdaq's file framing and parses each message.
//
// In the capture files every message is preceded by a 2-byte big-endian
// length:
//
//   | len (2) | message (len bytes) | len (2) | message (len bytes) | ...
//
// The length prefix is not part of ITCH itself; it is how the file marks
// message boundaries. It also means a message the parser does not understand
// can still be stepped over, which parse_message alone cannot do.
template <typename Handler>
ReadStats for_each_message(std::span<const std::uint8_t> buffer, Handler& handler) {
  ReadStats stats;
  const std::uint8_t* p = buffer.data();
  std::size_t remaining = buffer.size();

  while (remaining >= 2) {
    const std::size_t length = load_be16(p);
    if (remaining - 2 < length) break;  // final message is cut off

    if (parse_message(p + 2, length, handler) == length && length != 0) {
      ++stats.messages;
    } else {
      ++stats.unparsed;
    }

    p += 2 + length;
    remaining -= 2 + length;
  }

  stats.bytes_consumed = buffer.size() - remaining;
  stats.complete = remaining == 0;
  return stats;
}

}  // namespace itchbook
