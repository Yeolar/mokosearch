#include "moko/base/Varint.h"

#include <cstdint>
#include <limits>
#include <string>
#include <string_view>

#include <gtest/gtest.h>

namespace moko {
namespace {

std::string encode(uint64_t value) {
  std::string out;
  appendVarint(out, value);
  return out;
}

bool decode(std::string_view bytes, uint64_t* value) {
  const char* cursor = bytes.data();
  const char* end = bytes.data() + bytes.size();
  return readVarint(cursor, end, *value) && cursor == end;
}

TEST(VarintTest, CanonicalEncoding) {
  EXPECT_EQ(encode(0), std::string("\0", 1));
  EXPECT_EQ(encode(1), std::string("\x01", 1));
  EXPECT_EQ(encode(127), std::string("\x7f", 1));
  EXPECT_EQ(encode(128), std::string("\x80\x01", 2));
  EXPECT_EQ(encode(300), std::string("\xac\x02", 2));
  EXPECT_EQ(encode(std::numeric_limits<uint64_t>::max()).size(), 10u);
}

TEST(VarintTest, RoundTripsBoundaryValues) {
  const uint64_t values[] = {
      0,
      1,
      127,
      128,
      300,
      16383,
      16384,
      (uint64_t{1} << 32) - 1,
      uint64_t{1} << 32,
      std::numeric_limits<uint64_t>::max(),
  };
  for (const uint64_t value : values) {
    const std::string bytes = encode(value);
    uint64_t decoded = 0;
    EXPECT_TRUE(decode(bytes, &decoded)) << value;
    EXPECT_EQ(decoded, value);
  }
  EXPECT_EQ(encode(std::numeric_limits<uint64_t>::max()),
            std::string("\xff\xff\xff\xff\xff\xff\xff\xff\xff\x01", 10));
}

TEST(VarintTest, RejectsTruncatedAndOverlongEncodings) {
  uint64_t value = 0;
  EXPECT_FALSE(decode("", &value));
  EXPECT_FALSE(decode(std::string_view("\x80", 1), &value));
  EXPECT_FALSE(decode(std::string_view("\x80\x80", 2), &value));
  EXPECT_FALSE(decode(std::string_view("\x80\x00", 2), &value));
  EXPECT_FALSE(decode(std::string_view("\x80\x80\x00", 3), &value));
  EXPECT_FALSE(decode(std::string_view(
                          "\xff\xff\xff\xff\xff\xff\xff\xff\xff\x02", 10),
                      &value));
  EXPECT_FALSE(decode(std::string_view(
                          "\xff\xff\xff\xff\xff\xff\xff\xff\xff\x80", 10),
                      &value));
}

TEST(VarintTest, CursorOnlyMovesOnSuccess) {
  const std::string truncated("\x80", 1);
  const char* cursor = truncated.data();
  const char* end = truncated.data() + truncated.size();
  uint64_t value = 0;
  EXPECT_FALSE(readVarint(cursor, end, value));
  EXPECT_EQ(cursor, truncated.data());

  const std::string valid("\xac\x02", 2);
  cursor = valid.data();
  end = valid.data() + valid.size();
  ASSERT_TRUE(readVarint(cursor, end, value));
  EXPECT_EQ(value, 300u);
  EXPECT_EQ(cursor, end);
}

}  // namespace
}  // namespace moko
