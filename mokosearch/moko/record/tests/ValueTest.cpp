#include "moko/record/Value.h"

#include <cstdint>
#include <limits>
#include <stdexcept>
#include <string>

#include <gtest/gtest.h>

namespace moko {
namespace {

TEST(ValueTest, BasicTypes) {
  Value nullValue;
  EXPECT_TRUE(nullValue.isNull());
  EXPECT_EQ(nullValue.type(), Value::Type::Null);
  EXPECT_EQ(nullValue.typeName(), std::string("null"));
  EXPECT_EQ(nullValue.size(), 0u);

  const Value boolean(true);
  EXPECT_TRUE(boolean.isBool());
  EXPECT_TRUE(boolean.asBool());

  const Value signedValue(-42);
  EXPECT_TRUE(signedValue.isInt());
  EXPECT_EQ(signedValue.asInt(), -42);

  const Value unsignedValue(uint64_t{42});
  EXPECT_TRUE(unsignedValue.isUint());
  EXPECT_EQ(unsignedValue.asUint(), 42u);
  EXPECT_EQ(unsignedValue.asInt(), 42);
  EXPECT_DOUBLE_EQ(unsignedValue.asDouble(), 42.0);

  const Value floatingValue(1.5F);
  EXPECT_TRUE(floatingValue.isDouble());
  EXPECT_DOUBLE_EQ(floatingValue.asDouble(), 1.5);

  const Value stringValue("hello");
  EXPECT_TRUE(stringValue.isString());
  EXPECT_EQ(stringValue.asString(), "hello");
  EXPECT_EQ(stringValue.size(), 5u);

  const std::string withNul("a\0b", 3);
  const Value nulValue(withNul);
  EXPECT_EQ(nulValue.asString().size(), 3u);
  EXPECT_EQ(nulValue.asString()[1], '\0');

  const Value nullCString(static_cast<const char*>(nullptr));
  EXPECT_TRUE(nullCString.isNull());

  const uint64_t maxUint = std::numeric_limits<uint64_t>::max();
  const Value maxUintValue(maxUint);
  EXPECT_TRUE(maxUintValue.isUint());
  EXPECT_EQ(maxUintValue.asUint(), maxUint);
  EXPECT_THROW(maxUintValue.asInt(), std::out_of_range);

  const Value negative(-1);
  EXPECT_THROW(negative.asUint(), std::out_of_range);
  EXPECT_THROW(negative.asBool(), std::runtime_error);
  EXPECT_THROW(negative.asString(), std::runtime_error);
  EXPECT_THROW(negative.asArray(), std::runtime_error);
}

TEST(ValueTest, ObjectAndArrayAccess) {
  Value document = Value::object(
      {{"title", "hello"}, {"views", 3}, {"published", true}});
  EXPECT_TRUE(document.isObject());
  EXPECT_EQ(document.size(), 3u);
  EXPECT_EQ(document["title"], Value("hello"));
  EXPECT_EQ(document["views"], Value(3));

  document["tags"] = Value::array({"a", "b"});
  ASSERT_TRUE(document["tags"].isArray());
  EXPECT_EQ(document["tags"].size(), 2u);
  EXPECT_EQ(document["tags"][0], Value("a"));
  EXPECT_EQ(document["tags"][1], Value("b"));

  document.set("views", 5);
  EXPECT_EQ(document["views"].asInt(), 5);
  EXPECT_EQ(document.size(), 4u);
  EXPECT_TRUE(document.erase("published"));
  EXPECT_FALSE(document.erase("published"));
  EXPECT_EQ(document.find("published"), nullptr);
  EXPECT_NE(document.find("title"), nullptr);

  const Value& constDocument = document;
  EXPECT_EQ(constDocument["title"].asString(), "hello");
  EXPECT_THROW(constDocument["missing"], std::out_of_range);

  Value inserted;
  inserted["a"] = 1;
  EXPECT_TRUE(inserted.isObject());
  EXPECT_EQ(inserted["a"].asInt(), 1);

  Value array = Value::array({1, 2, 3});
  array.push_back(4);
  EXPECT_EQ(array.size(), 4u);
  EXPECT_EQ(array[3].asInt(), 4);
  EXPECT_THROW(array[4], std::out_of_range);
  EXPECT_THROW(document["title"][0], std::runtime_error);
  EXPECT_THROW(Value(1).push_back(2), std::runtime_error);
  EXPECT_THROW(document.find("title")->asArray(), std::runtime_error);
}

TEST(ValueTest, Equality) {
  EXPECT_TRUE(Value(5) == Value(5u));
  EXPECT_TRUE(Value(5) == Value(5.0));
  EXPECT_TRUE(Value(5u) == Value(5.0));
  EXPECT_FALSE(Value(5) == Value(4u));
  EXPECT_FALSE(Value(5) == Value(5.5));
  EXPECT_FALSE(Value(-1) == Value(uint64_t{1} << 63));
  EXPECT_FALSE(Value(std::numeric_limits<double>::quiet_NaN()) ==
               Value(std::numeric_limits<double>::quiet_NaN()));

  const Value lhs = Value::object({{"a", 1}, {"b", Value::array({1, 2})}});
  const Value rhs = Value::object({{"b", Value::array({1, 2})}, {"a", 1}});
  EXPECT_TRUE(lhs == rhs);
  EXPECT_FALSE(lhs == Value::object({{"a", 1}}));
  EXPECT_TRUE(Value::array({1, 2}) == Value::array({1u, 2.0}));
  EXPECT_FALSE(Value::array({1, 2}) == Value::array({2, 1}));
  EXPECT_FALSE(Value("1") == Value(1));
  EXPECT_TRUE(Value(nullptr) == Value());
}

TEST(ValueTest, SmallIntegerConstruction) {
  const int8_t small = -5;
  const Value value(small);
  EXPECT_TRUE(value.isInt());
  EXPECT_EQ(value.asInt(), -5);

  const uint8_t byte = 250;
  const Value unsignedValue(byte);
  EXPECT_TRUE(unsignedValue.isUint());
  EXPECT_EQ(unsignedValue.asUint(), 250u);

  const Value fromSignedChar(static_cast<signed char>(-7));
  EXPECT_EQ(fromSignedChar.asInt(), -7);
  const Value fromSize(static_cast<size_t>(9));
  EXPECT_TRUE(fromSize.isUint());
}

}  // namespace
}  // namespace moko
