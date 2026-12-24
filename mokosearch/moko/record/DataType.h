#pragma once

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace moko {

/// Scalar types of the forward-record layout.
///
/// `Unknown` is only used while parsing/validating and never appears in a
/// valid schema.
enum class DataType : uint8_t {
  Unknown = 0,
  Bool,
  Int8,
  Int16,
  Int32,
  Int64,
  Uint8,
  Uint16,
  Uint32,
  Uint64,
  Float,
  Double,
  String,
};

const char* dataTypeName(DataType type);
DataType parseDataType(std::string_view name);

bool isBool(DataType type);
bool isIntegral(DataType type);
bool isFloat(DataType type);
bool isArithmetic(DataType type);
bool isString(DataType type);
bool isSigned(DataType type);

/// Width of the inline representation. Strings are stored as an int64 arena
/// block offset, hence 8 bytes.
size_t dataTypeSize(DataType type);

}  // namespace moko
