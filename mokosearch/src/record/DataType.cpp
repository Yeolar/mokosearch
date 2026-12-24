#include "moko/record/DataType.h"

#include <algorithm>
#include <cctype>
#include <stdexcept>
#include <string>

namespace moko {

const char* dataTypeName(DataType type) {
  switch (type) {
    case DataType::Bool: return "bool";
    case DataType::Int8: return "int8";
    case DataType::Int16: return "int16";
    case DataType::Int32: return "int32";
    case DataType::Int64: return "int64";
    case DataType::Uint8: return "uint8";
    case DataType::Uint16: return "uint16";
    case DataType::Uint32: return "uint32";
    case DataType::Uint64: return "uint64";
    case DataType::Float: return "float";
    case DataType::Double: return "double";
    case DataType::String: return "string";
    case DataType::Unknown: return "unknown";
  }
  return "unknown";
}

DataType parseDataType(std::string_view name) {
  std::string lowered(name);
  std::transform(lowered.begin(), lowered.end(), lowered.begin(),
                 [](unsigned char c) {
                   return static_cast<char>(std::tolower(c));
                 });
  if (lowered == "bool" || lowered == "boolean") return DataType::Bool;
  if (lowered == "int8") return DataType::Int8;
  if (lowered == "int16") return DataType::Int16;
  if (lowered == "int32") return DataType::Int32;
  if (lowered == "int64") return DataType::Int64;
  if (lowered == "uint8") return DataType::Uint8;
  if (lowered == "uint16") return DataType::Uint16;
  if (lowered == "uint32") return DataType::Uint32;
  if (lowered == "uint64") return DataType::Uint64;
  if (lowered == "float") return DataType::Float;
  if (lowered == "double") return DataType::Double;
  if (lowered == "string" || lowered == "str") return DataType::String;
  return DataType::Unknown;
}

bool isBool(DataType type) { return type == DataType::Bool; }

bool isIntegral(DataType type) {
  switch (type) {
    case DataType::Int8:
    case DataType::Int16:
    case DataType::Int32:
    case DataType::Int64:
    case DataType::Uint8:
    case DataType::Uint16:
    case DataType::Uint32:
    case DataType::Uint64:
      return true;
    default:
      return false;
  }
}

bool isFloat(DataType type) {
  return type == DataType::Float || type == DataType::Double;
}

bool isArithmetic(DataType type) { return isIntegral(type) || isFloat(type); }

bool isString(DataType type) { return type == DataType::String; }

bool isSigned(DataType type) {
  switch (type) {
    case DataType::Int8:
    case DataType::Int16:
    case DataType::Int32:
    case DataType::Int64:
      return true;
    default:
      return false;
  }
}

size_t dataTypeSize(DataType type) {
  switch (type) {
    case DataType::Bool: return 1;
    case DataType::Int8:
    case DataType::Uint8: return 1;
    case DataType::Int16:
    case DataType::Uint16: return 2;
    case DataType::Int32:
    case DataType::Uint32:
    case DataType::Float: return 4;
    case DataType::Int64:
    case DataType::Uint64:
    case DataType::Double:
    case DataType::String: return 8;
    case DataType::Unknown:
      break;
  }
  throw std::invalid_argument("moko: invalid data type");
}

}  // namespace moko
