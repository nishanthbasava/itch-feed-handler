// Readers for big-endian ("network order") integers at any byte address.
//
// ITCH sends every integer most-significant byte first. These functions turn
// the bytes at `p` into a normal integer for the machine we are running on.
// `p` does not need to be aligned, and nothing past the field is read.
#pragma once

#include <bit>
#include <cstdint>
#include <cstring>

namespace itchbook {

namespace detail {

// True when the host stores the least-significant byte first (x86, ARM Macs).
inline constexpr bool host_is_little = std::endian::native == std::endian::little;

}  // namespace detail

inline std::uint16_t load_be16(const std::uint8_t* p) noexcept {
  std::uint16_t v;
  std::memcpy(&v, p, sizeof v);
  return detail::host_is_little ? __builtin_bswap16(v) : v;
}

inline std::uint32_t load_be32(const std::uint8_t* p) noexcept {
  std::uint32_t v;
  std::memcpy(&v, p, sizeof v);
  return detail::host_is_little ? __builtin_bswap32(v) : v;
}

inline std::uint64_t load_be64(const std::uint8_t* p) noexcept {
  std::uint64_t v;
  std::memcpy(&v, p, sizeof v);
  return detail::host_is_little ? __builtin_bswap64(v) : v;
}

// ITCH timestamps are 6 bytes: nanoseconds since midnight. There is no 48-bit
// integer type, so copy the 6 bytes into the *last* 6 bytes of a zeroed
// 64-bit value and treat that as a big-endian 64-bit number whose top two
// bytes are zero.
inline std::uint64_t load_be48(const std::uint8_t* p) noexcept {
  std::uint64_t v = 0;
  std::memcpy(reinterpret_cast<unsigned char*>(&v) + 2, p, 6);
  return detail::host_is_little ? __builtin_bswap64(v) : v;
}

}  // namespace itchbook
