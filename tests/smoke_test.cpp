// Proves the toolchain works end to end: CMake configures, GoogleTest is
// fetched and linked, and the compiler really is in C++20 mode.
#include <gtest/gtest.h>

#include <bit>

TEST(Smoke, CompilerIsInCpp20Mode) {
  EXPECT_GE(__cplusplus, 202002L);
}

// ITCH is big-endian on the wire. This machine is little-endian, so the
// parser will have to swap bytes. If this ever fails, we are on a
// big-endian machine and the byte-swapping code needs a second look.
TEST(Smoke, HostIsLittleEndian) {
  EXPECT_EQ(std::endian::native, std::endian::little);
}
