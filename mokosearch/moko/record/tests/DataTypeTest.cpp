#include "moko/record/DataType.h"

#include <cctype>
#include <stdexcept>
#include <string>
#include <vector>

#include <gtest/gtest.h>

namespace moko {
namespace {

TEST(DataTypeTest, NamesAndParsing) {
  struct Entry {
    DataType type;
    const char* name;
  };
  const std::vector<Entry> entries = {
      {DataType::Unknown, "unknown"}, {DataType::Bool, "bool"},
      {DataType::Int8, "int8"},       {DataType::Int16, "int16"},
      {DataType::Int32, "int32"},     {DataType::Int64, "int64"},
      {DataType::Uint8, "uint8"},     {DataType::Uint16, "uint16"},
      {DataType::Uint32, "uint32"},   {DataType::Uint64, "uint64"},
      {DataType::Float, "float"},     {DataType::Double, "double"},
      {DataType::String, "string"},
  };
  for (const Entry& entry : entries) {
    EXPECT_STREQ(dataTypeName(entry.type), entry.name);
    EXPECT_EQ(parseDataType(entry.name), entry.type);
    std::string upper(entry.name);
    for (char& c : upper) {
      c = static_cast<char>(
          std::toupper(static_cast<unsigned char>(c)));
    }
    EXPECT_EQ(parseDataType(upper), entry.type);
  }

  EXPECT_EQ(parseDataType("boolean"), DataType::Bool);
  EXPECT_EQ(parseDataType("BOOLEAN"), DataType::Bool);
  EXPECT_EQ(parseDataType("str"), DataType::String);
  EXPECT_EQ(parseDataType("STRING"), DataType::String);
  EXPECT_EQ(parseDataType(""), DataType::Unknown);
  EXPECT_EQ(parseDataType("int128"), DataType::Unknown);
  EXPECT_EQ(parseDataType(" bool "), DataType::Unknown);
  EXPECT_STREQ(dataTypeName(static_cast<DataType>(255)), "unknown");
}

TEST(DataTypeTest, Classification) {
  struct Expectations {
    DataType type;
    bool isBool;
    bool isIntegral;
    bool isFloat;
    bool isSigned;
  };
  const std::vector<Expectations> cases = {
      {DataType::Unknown, false, false, false, false},
      {DataType::Bool, true, false, false, false},
      {DataType::Int8, false, true, false, true},
      {DataType::Int16, false, true, false, true},
      {DataType::Int32, false, true, false, true},
      {DataType::Int64, false, true, false, true},
      {DataType::Uint8, false, true, false, false},
      {DataType::Uint16, false, true, false, false},
      {DataType::Uint32, false, true, false, false},
      {DataType::Uint64, false, true, false, false},
      {DataType::Float, false, false, true, false},
      {DataType::Double, false, false, true, false},
      {DataType::String, false, false, false, false},
  };
  for (const Expectations& c : cases) {
    EXPECT_EQ(isBool(c.type), c.isBool);
    EXPECT_EQ(isIntegral(c.type), c.isIntegral);
    EXPECT_EQ(isFloat(c.type), c.isFloat);
    EXPECT_EQ(isArithmetic(c.type), c.isIntegral || c.isFloat);
    EXPECT_EQ(isString(c.type), c.type == DataType::String);
    EXPECT_EQ(isSigned(c.type), c.isSigned);
  }
}

TEST(DataTypeTest, Sizes) {
  EXPECT_EQ(dataTypeSize(DataType::Bool), 1u);
  EXPECT_EQ(dataTypeSize(DataType::Int8), 1u);
  EXPECT_EQ(dataTypeSize(DataType::Uint8), 1u);
  EXPECT_EQ(dataTypeSize(DataType::Int16), 2u);
  EXPECT_EQ(dataTypeSize(DataType::Uint16), 2u);
  EXPECT_EQ(dataTypeSize(DataType::Int32), 4u);
  EXPECT_EQ(dataTypeSize(DataType::Uint32), 4u);
  EXPECT_EQ(dataTypeSize(DataType::Float), 4u);
  EXPECT_EQ(dataTypeSize(DataType::Int64), 8u);
  EXPECT_EQ(dataTypeSize(DataType::Uint64), 8u);
  EXPECT_EQ(dataTypeSize(DataType::Double), 8u);
  EXPECT_EQ(dataTypeSize(DataType::String), 8u);
  EXPECT_THROW(dataTypeSize(DataType::Unknown), std::invalid_argument);
}

}  // namespace
}  // namespace moko
