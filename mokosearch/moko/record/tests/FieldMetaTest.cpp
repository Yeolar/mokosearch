#include "moko/record/FieldMeta.h"

#include <stdexcept>
#include <string>

#include <gtest/gtest.h>

namespace moko {
namespace {

TEST(FieldMetaTest, ValidationAndCanonicalization) {
  EXPECT_THROW(FieldMeta("", 1, DataType::String), std::invalid_argument);
  EXPECT_THROW(FieldMeta("a", 0, DataType::String), std::invalid_argument);
  EXPECT_THROW(FieldMeta("a", -1, DataType::String), std::invalid_argument);
  EXPECT_THROW(FieldMeta("a", 65536, DataType::String), std::invalid_argument);
  EXPECT_NO_THROW(FieldMeta("a", 65535, DataType::String));
  EXPECT_THROW(FieldMeta("a", 1, DataType::Unknown), std::invalid_argument);
  EXPECT_THROW(FieldMeta("a", 1, DataType::Bool, 4), std::invalid_argument);
  EXPECT_THROW(FieldMeta("a", 1, DataType::Int8, 9), std::invalid_argument);
  EXPECT_THROW(FieldMeta("a", 1, DataType::Int16, 17),
               std::invalid_argument);
  EXPECT_THROW(FieldMeta("a", 1, DataType::Int32, 33),
               std::invalid_argument);
  EXPECT_THROW(FieldMeta("a", 1, DataType::Int64, 65),
               std::invalid_argument);
  EXPECT_THROW(FieldMeta("a", 1, DataType::Uint8, 9),
               std::invalid_argument);

  EXPECT_EQ(FieldMeta("a", 1, DataType::Bool).bits(), 1u);
  EXPECT_TRUE(FieldMeta("a", 1, DataType::Bool).isCompact());
  EXPECT_TRUE(FieldMeta("a", 1, DataType::Int8, 4).isCompact());
  EXPECT_EQ(FieldMeta("a", 1, DataType::Int8, 8).bits(), 0u);
  EXPECT_FALSE(FieldMeta("a", 1, DataType::Int8, 8).isCompact());
  EXPECT_TRUE(FieldMeta("a", 1, DataType::Int16, 8).isCompact());
  EXPECT_EQ(FieldMeta("a", 1, DataType::Int16, 16).bits(), 0u);
  EXPECT_FALSE(FieldMeta("a", 1, DataType::Uint32, 32).isCompact());
  EXPECT_EQ(FieldMeta("a", 1, DataType::Float, 32).bits(), 0u);
  EXPECT_EQ(FieldMeta("a", 1, DataType::Float, 2).bits(), 0u);
  EXPECT_EQ(FieldMeta("a", 1, DataType::Double, 64).bits(), 0u);
  EXPECT_EQ(FieldMeta("a", 1, DataType::String, 64).bits(), 0u);
  EXPECT_FALSE(FieldMeta("a", 1, DataType::Float, 32).isCompact());
  EXPECT_FALSE(FieldMeta("a", 1, DataType::String, 64).isCompact());

  EXPECT_TRUE(FieldMeta("a", 1, DataType::Int32, 0) ==
              FieldMeta("a", 1, DataType::Int32, 32));
  EXPECT_TRUE(FieldMeta("a", 1, DataType::Bool, 0) ==
              FieldMeta("a", 1, DataType::Bool, 1));
  EXPECT_TRUE(FieldMeta("a", 1, DataType::Float, 0) ==
              FieldMeta("a", 1, DataType::Float, 32));
  EXPECT_TRUE(FieldMeta("a", 1, DataType::String, 0) ==
              FieldMeta("a", 1, DataType::String, 64));
  EXPECT_FALSE(FieldMeta("a", 1, DataType::Int32, 0) ==
               FieldMeta("b", 1, DataType::Int32, 0));
  EXPECT_FALSE(FieldMeta("a", 1, DataType::Int32, 0) ==
               FieldMeta("a", 2, DataType::Int32, 0));
  EXPECT_FALSE(FieldMeta("a", 1, DataType::Int32, 0) ==
               FieldMeta("a", 1, DataType::Int64, 0));
  EXPECT_FALSE(FieldMeta("a", 1, DataType::Int32, 0) ==
               FieldMeta("a", 1, DataType::Int32, 0, 2));
}

TEST(FieldMetaTest, ShapeAndAccessors) {
  const FieldMeta scalar("s", 7, DataType::Int32);
  EXPECT_EQ(scalar.name(), "s");
  EXPECT_EQ(scalar.tag(), 7);
  EXPECT_EQ(scalar.type(), DataType::Int32);
  EXPECT_EQ(scalar.count(), 1u);
  EXPECT_FALSE(scalar.isArray());
  EXPECT_FALSE(scalar.isFixArray());
  EXPECT_FALSE(scalar.isVarArray());

  const FieldMeta fixed("f", 8, DataType::Int32, 0, 3);
  EXPECT_EQ(fixed.count(), 3u);
  EXPECT_TRUE(fixed.isArray());
  EXPECT_TRUE(fixed.isFixArray());
  EXPECT_FALSE(fixed.isVarArray());

  const FieldMeta variable("v", 9, DataType::String, 0, 0);
  EXPECT_EQ(variable.count(), 0u);
  EXPECT_TRUE(variable.isArray());
  EXPECT_FALSE(variable.isFixArray());
  EXPECT_TRUE(variable.isVarArray());
  EXPECT_FALSE(variable.isCompact());

  EXPECT_TRUE(FieldMeta("b", 1, DataType::Bool, 0, 0).isCompact());
  EXPECT_TRUE(FieldMeta("b", 1, DataType::Bool, 0, 0).isVarArray());
}

}  // namespace
}  // namespace moko
