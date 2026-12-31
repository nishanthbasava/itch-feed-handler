#include "itchbook/messages.hpp"

#include <gtest/gtest.h>

#include <type_traits>

using namespace itchbook;

// Lengths of the messages the book uses, as listed in the ITCH 5.0 spec.
// static_assert checks at compile time: a wrong table will not even build.
static_assert(message_length('A') == 36);
static_assert(message_length('F') == 40);
static_assert(message_length('E') == 31);
static_assert(message_length('C') == 36);
static_assert(message_length('X') == 23);
static_assert(message_length('D') == 19);
static_assert(message_length('U') == 35);

// Event sizes. These document the layout and catch an accidental reordering
// that would add padding. 8-byte members force the size to a multiple of 8.
static_assert(sizeof(AddOrder) == 32);                // 8+8+4+4+2+1, +5 tail padding
static_assert(sizeof(OrderExecuted) == 24);           // 8+8+4+2, +2
static_assert(sizeof(OrderExecutedWithPrice) == 32);  // 8+8+4+4+2+1, +5
static_assert(sizeof(OrderCancel) == 24);             // 8+8+4+2, +2
static_assert(sizeof(OrderDelete) == 24);             // 8+8+2, +6
static_assert(sizeof(OrderReplace) == 40);            // 8+8+8+4+4+2, +6
static_assert(sizeof(StockDirectory) == 24);          // 8+8+4+2, +2
static_assert(sizeof(SystemEvent) == 16);             // 8+1, +7
static_assert(sizeof(TradingAction) == 16);           // 8+2+1, +5
static_assert(alignof(AddOrder) == 8);

// Trivially copyable means "safe to copy as raw bytes", which is what lets
// these events travel through the SPSC queue later without constructors.
static_assert(std::is_trivially_copyable_v<AddOrder>);
static_assert(std::is_trivially_copyable_v<OrderReplace>);

TEST(Messages, EveryDefinedTypeIsLongEnoughForTheCommonHeader) {
  // Type (1) + stock locate (2) + tracking number (2) + timestamp (6) = 11.
  for (char type : {'S', 'R', 'H', 'Y', 'L', 'V', 'W', 'K', 'J', 'h', 'A', 'F',
                    'E', 'C', 'X', 'D', 'U', 'P', 'Q', 'B', 'I', 'N', 'O'}) {
    EXPECT_GE(message_length(type), 11u) << "type " << type;
  }
}

TEST(Messages, UnknownTypeHasLengthZero) {
  EXPECT_EQ(message_length('Z'), 0u);
  EXPECT_EQ(message_length('a'), 0u);  // types are case-sensitive: 'h' exists, 'a' does not
  EXPECT_EQ(message_length('\0'), 0u);
}

TEST(Messages, SideValuesAreTheWireCharacters) {
  EXPECT_EQ(static_cast<char>(Side::Buy), 'B');
  EXPECT_EQ(static_cast<char>(Side::Sell), 'S');
}

TEST(Messages, PriceHasFourImpliedDecimals) {
  EXPECT_DOUBLE_EQ(to_dollars(1'234'500), 123.45);
  EXPECT_DOUBLE_EQ(to_dollars(1), 0.0001);
  // The spec's stated maximum, $200,000.0000, fits in 32 bits.
  EXPECT_DOUBLE_EQ(to_dollars(2'000'000'000), 200'000.0);
}
