#include "moko/record/FieldMeta.h"

#include <stdexcept>
#include <utility>

namespace moko {

namespace {

unsigned typeWidthBits(DataType type) {
  switch (type) {
    case DataType::Bool: return 1;
    case DataType::Int8:
    case DataType::Uint8: return 8;
    case DataType::Int16:
    case DataType::Uint16: return 16;
    case DataType::Int32:
    case DataType::Uint32:
    case DataType::Float: return 32;
    case DataType::Int64:
    case DataType::Uint64:
    case DataType::Double:
    case DataType::String: return 64;
    case DataType::Unknown: break;
  }
  throw std::invalid_argument("moko: invalid field data type");
}

}  // namespace

FieldMeta::FieldMeta(std::string name,
                     int tag,
                     DataType type,
                     unsigned bits,
                     unsigned count)
    : name_(std::move(name)), tag_(tag), type_(type), count_(count) {
  if (name_.empty()) {
    throw std::invalid_argument("moko: field name must not be empty");
  }
  if (tag_ < 1 || tag_ > 65535) {
    throw std::invalid_argument("moko: field tag must be in [1, 65535]");
  }
  if (type_ == DataType::Unknown) {
    throw std::invalid_argument("moko: field '" + name_ + "' has unknown type");
  }

  if (type_ == DataType::Bool) {
    if (bits == 0) bits = 1;
    if (bits != 1) {
      throw std::invalid_argument("moko: bool field '" + name_ +
                                  "' must have bit width 1");
    }
    compact_ = true;
  } else if (isIntegral(type_)) {
    const unsigned width = typeWidthBits(type_);
    if (bits > width) {
      throw std::invalid_argument("moko: field '" + name_ +
                                  "' bit width exceeds its data type");
    }
    if (bits == width) bits = 0;
    compact_ = bits > 0;
  } else {
    // Float/double/string have no bit-packed representation. Their bits
    // field carries no meaning, so accept and canonicalize it.
    bits = 0;
    compact_ = false;
  }
  bits_ = bits;
}

bool operator==(const FieldMeta& lhs, const FieldMeta& rhs) {
  return lhs.name_ == rhs.name_ && lhs.tag_ == rhs.tag_ &&
         lhs.type_ == rhs.type_ && lhs.bits_ == rhs.bits_ &&
         lhs.count_ == rhs.count_;
}

}  // namespace moko
