#include "moko/storage/Keys.h"

#include <algorithm>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <vector>

#include <gtest/gtest.h>

namespace moko {
namespace storage {
namespace keys {
namespace {

bool startsWith(std::string_view text, std::string_view prefix) {
  return text.size() >= prefix.size() &&
         text.compare(0, prefix.size(), prefix) == 0;
}

bool bytesLess(const std::string& lhs, const std::string& rhs) {
  return std::lexicographical_compare(
      lhs.begin(), lhs.end(), rhs.begin(), rhs.end(),
      [](char a, char b) {
        return static_cast<unsigned char>(a) <
               static_cast<unsigned char>(b);
      });
}

TEST(KeysTest, BigEndianOrdinalsSortNumerically) {
  for (uint64_t i = 1; i < 300; ++i) {
    EXPECT_LT(docKey(i - 1), docKey(i));
    EXPECT_LT(postingBlockKey(3, i - 1), postingBlockKey(3, i));
  }
  EXPECT_LT(docKey(255), docKey(256));
  EXPECT_EQ(docKey(1).size(), 8u);
  EXPECT_EQ(postingPrefix(3).size(), 4u);
  EXPECT_EQ(postingBlockKey(3, 1).size(), 12u);
  EXPECT_TRUE(startsWith(postingBlockKey(3, 100), postingPrefix(3)));
  EXPECT_LT(postingBlockKey(1, 100), postingBlockKey(2, 0));
  EXPECT_LT(termKey(1, "z"), termKey(2, "a"));
  EXPECT_THROW(fieldPrefix(0), std::invalid_argument);
  EXPECT_THROW(postingPrefix(0), std::invalid_argument);
}

TEST(KeysTest, EscapingRoundTripsAndPreservesOrder) {
  const std::vector<std::string> terms = {
      "",
      std::string("\0", 1),
      "a",
      std::string("a\0", 2),
      std::string("a\0b", 3),
      std::string("a\x01", 2),
      "ab",
      "b",
      std::string("\xff", 1),
  };
  std::vector<std::string> sorted = terms;
  std::sort(sorted.begin(), sorted.end(), bytesLess);
  for (size_t i = 0; i < sorted.size(); ++i) {
    const std::string key = termKey(5, sorted[i]);
    EXPECT_TRUE(startsWith(key, fieldPrefix(5)));
    int tag = 0;
    std::string decoded;
    ASSERT_TRUE(decodeTermKey(key, &tag, &decoded));
    EXPECT_EQ(tag, 5);
    EXPECT_EQ(decoded, sorted[i]);
    if (i > 0) EXPECT_LT(termKey(5, sorted[i - 1]), key);
  }
}

TEST(KeysTest, DecodeRejectsMalformedKeys) {
  EXPECT_FALSE(decodeTermKey("", nullptr, nullptr));
  EXPECT_FALSE(decodeTermKey(fieldPrefix(1), nullptr, nullptr));
  const std::string good = termKey(1, "x");
  EXPECT_FALSE(decodeTermKey(std::string_view(good).substr(0, good.size() - 1),
                             nullptr, nullptr));
  EXPECT_FALSE(decodeTermKey(good + "x", nullptr, nullptr));
  std::string badEscape = fieldPrefix(1);
  badEscape.append("\x00\x02\x00\x00", 4);
  EXPECT_FALSE(decodeTermKey(badEscape, nullptr, nullptr));
  std::string trailing = termKey(1, "x");
  trailing.push_back('x');
  EXPECT_FALSE(decodeTermKey(trailing, nullptr, nullptr));
}

TEST(KeysTest, PrefixScansMatchOnlyTheEscapedPrefix) {
  const std::string prefix = termPrefix(3, std::string("a\0", 2));
  const std::string termA = termKey(3, std::string("a\0b", 3));
  const std::string termB = termKey(3, std::string("a\x01", 2));
  const std::string termC = termKey(3, "ab");
  EXPECT_TRUE(startsWith(termA, prefix));
  EXPECT_FALSE(startsWith(termB, prefix));
  EXPECT_FALSE(startsWith(termC, prefix));
  EXPECT_FALSE(startsWith(termKey(4, std::string("a\0b", 3)), prefix));
  EXPECT_TRUE(startsWith(postingBlockKey(5, 42), postingPrefix(5)));
  EXPECT_FALSE(startsWith(postingBlockKey(5, 42), postingPrefix(6)));
}

}  // namespace
}  // namespace keys
}  // namespace storage
}  // namespace moko
