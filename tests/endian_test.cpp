#include "itchbook/endian.hpp"

#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <memory>

using namespace itchbook;

TEST(Endian, Load16PutsFirstByteHighest) {
  const std::array<std::uint8_t, 2> b{0x12, 0x34};
  EXPECT_EQ(load_be16(b.data()), 0x1234);
}

TEST(Endian, Load32PutsFirstByteHighest) {
  const std::array<std::uint8_t, 4> b{0x12, 0x34, 0x56, 0x78};
  EXPECT_EQ(load_be32(b.data()), 0x12345678u);
}

TEST(Endian, Load48PutsFirstByteHighest) {
  const std::array<std::uint8_t, 6> b{0x01, 0x02, 0x03, 0x04, 0x05, 0x06};
  EXPECT_EQ(load_be48(b.data()), 0x010203040506ull);
}

TEST(Endian, Load64PutsFirstByteHighest) {
  const std::array<std::uint8_t, 8> b{0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08};
  EXPECT_EQ(load_be64(b.data()), 0x0102030405060708ull);
}

// A set top bit must not turn into a negative number or smear into the
// upper bytes when the value is widened.
TEST(Endian, HighBitDoesNotSignExtend) {
  const std::array<std::uint8_t, 8> b{0xFF, 0xFE, 0xFD, 0xFC, 0xFB, 0xFA, 0xF9, 0xF8};
  EXPECT_EQ(load_be16(b.data()), 0xFFFE);
  EXPECT_EQ(load_be32(b.data()), 0xFFFEFDFCu);
  EXPECT_EQ(load_be48(b.data()), 0xFFFEFDFCFBFAull);
  EXPECT_EQ(load_be64(b.data()), 0xFFFEFDFCFBFAF9F8ull);
}

// ITCH fields sit at odd offsets (a message starts with a 1-byte type).
// Reading at offset 1 must work, and UBSan must not report a misaligned load.
TEST(Endian, ReadsFromUnalignedAddress) {
  alignas(8) const std::array<std::uint8_t, 9> b{0xAA, 0x01, 0x02, 0x03, 0x04,
                                                 0x05, 0x06, 0x07, 0x08};
  EXPECT_EQ(load_be16(b.data() + 1), 0x0102);
  EXPECT_EQ(load_be32(b.data() + 1), 0x01020304u);
  EXPECT_EQ(load_be48(b.data() + 1), 0x010203040506ull);
  EXPECT_EQ(load_be64(b.data() + 1), 0x0102030405060708ull);
}

// The buffer is exactly 6 heap bytes. If load_be48 read 8 bytes "for speed",
// AddressSanitizer would report a heap-buffer-overflow here.
TEST(Endian, Load48ReadsExactlySixBytes) {
  auto b = std::make_unique<std::uint8_t[]>(6);
  for (std::uint8_t i = 0; i < 6; ++i) b[i] = static_cast<std::uint8_t>(i + 1);
  EXPECT_EQ(load_be48(b.get()), 0x010203040506ull);
}
