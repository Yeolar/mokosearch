#include "moko/record/RecordMeta.h"

#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include <gtest/gtest.h>

namespace moko {
namespace {

TEST(RecordMetaTest, AddFieldAndLookup) {
  RecordMeta meta;
  EXPECT_TRUE(meta.empty());
  EXPECT_EQ(meta.size(), 0u);
  EXPECT_EQ(meta.maxTag(), 0);

  meta.addField("a", DataType::Int32);
  meta.addField("b", DataType::String);
  meta.add(FieldMeta("c", 7, DataType::Bool));
  EXPECT_FALSE(meta.empty());
  EXPECT_EQ(meta.size(), 3u);
  EXPECT_EQ(meta.maxTag(), 7);

  ASSERT_NE(meta.find("a"), nullptr);
  EXPECT_EQ(meta.find("a")->tag(), 1);
  ASSERT_NE(meta.find(std::string_view("b")), nullptr);
  EXPECT_EQ(meta.find("b")->tag(), 2);
  EXPECT_EQ(meta.find("missing"), nullptr);
  ASSERT_NE(meta.findByTag(7), nullptr);
  EXPECT_EQ(meta.findByTag(7)->name(), "c");
  EXPECT_EQ(meta.findByTag(0), nullptr);
  EXPECT_EQ(meta.findByTag(3), nullptr);

  std::vector<std::string> order;
  for (const FieldMeta& field : meta) order.push_back(field.name());
  EXPECT_EQ(order, (std::vector<std::string>{"a", "b", "c"}));
  const auto& fields = meta.fields();
  ASSERT_EQ(fields.size(), 3u);
  EXPECT_EQ(fields[0].name(), "a");
  EXPECT_EQ(fields[1].name(), "b");
  EXPECT_EQ(fields[2].name(), "c");
}

TEST(RecordMetaTest, RejectsDuplicatesAndKeepsState) {
  RecordMeta meta;
  meta.addField("a", DataType::Int32);
  meta.addField("b", DataType::String);
  EXPECT_THROW(meta.addField("a", DataType::Bool), std::invalid_argument);
  EXPECT_THROW(meta.add(FieldMeta("c", 1, DataType::Bool)),
               std::invalid_argument);
  EXPECT_EQ(meta.size(), 2u);
  EXPECT_EQ(meta.maxTag(), 2);
  EXPECT_EQ(meta.find("a")->tag(), 1);
  EXPECT_EQ(meta.find("b")->tag(), 2);
  EXPECT_EQ(meta.find("c"), nullptr);

  EXPECT_EQ(meta.addField("c", DataType::Bool).find("c")->tag(), 3);
  EXPECT_EQ(meta.maxTag(), 3);
}

TEST(RecordMetaTest, TagAllocationAndOverflow) {
  RecordMeta meta;
  meta.add(FieldMeta("first", 5, DataType::String));
  EXPECT_EQ(meta.maxTag(), 5);
  meta.addField("next", DataType::Bool);
  EXPECT_EQ(meta.find("next")->tag(), 6);

  RecordMeta maxed;
  maxed.add(FieldMeta("last", 65535, DataType::Bool));
  EXPECT_EQ(maxed.maxTag(), 65535);
  EXPECT_THROW(maxed.addField("overflow", DataType::Bool),
               std::invalid_argument);
}

TEST(RecordMetaTest, ConstructorOrderingAndEquality) {
  const RecordMeta::Fields fields = {
      FieldMeta("x", 2, DataType::Int32),
      FieldMeta("y", 1, DataType::String),
  };
  const RecordMeta meta(fields);
  EXPECT_EQ(meta.size(), 2u);
  EXPECT_EQ(meta.maxTag(), 2);
  EXPECT_EQ(meta.find("x")->tag(), 2);
  EXPECT_EQ(meta.find("y")->tag(), 1);
  EXPECT_EQ(meta.findByTag(2)->name(), "x");
  EXPECT_EQ(meta.findByTag(1)->name(), "y");

  const RecordMeta same = [] {
    RecordMeta copy;
    copy.addField("x", DataType::Int32);
    copy.addField("y", DataType::String);
    return copy;
  }();
  // The tags differ from `fields`, so the schemas are not equal.
  EXPECT_NE(meta, same);

  const RecordMeta reordered(
      {fields[1], fields[0]});
  EXPECT_NE(meta, reordered);

  const RecordMeta equalCopy(fields);
  EXPECT_EQ(meta, equalCopy);

  EXPECT_THROW(RecordMeta({FieldMeta("dup", 1, DataType::Bool),
                           FieldMeta("dup", 2, DataType::Bool)}),
               std::invalid_argument);
  EXPECT_THROW(RecordMeta({FieldMeta("a", 1, DataType::Bool),
                           FieldMeta("b", 1, DataType::Bool)}),
               std::invalid_argument);

  RecordMeta canonicalA;
  canonicalA.add(FieldMeta("v", 1, DataType::Int32, 0));
  RecordMeta canonicalB;
  canonicalB.add(FieldMeta("v", 1, DataType::Int32, 32));
  EXPECT_EQ(canonicalA, canonicalB);
}

}  // namespace
}  // namespace moko
