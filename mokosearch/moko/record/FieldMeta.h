#pragma once

#include <string>

#include "moko/record/DataType.h"

namespace moko {

/// Metadata of one field in a record.
///
/// `count` is 1 for a scalar, 0 for a variable-length array and >1 for a
/// fixed-length array. For integral fields `bits` selects bit-packed
/// storage: 0 (or the full type width) means raw storage and
/// `0 < bits < type width` means bit-packed. For bool the width is always 1.
/// `bits` is ignored and normalized to 0 for float, double and string.
class FieldMeta {
 public:
  FieldMeta() = default;
  FieldMeta(std::string name,
            int tag,
            DataType type,
            unsigned bits = 0,
            unsigned count = 1);

  const std::string& name() const { return name_; }
  int tag() const { return tag_; }
  DataType type() const { return type_; }
  unsigned bits() const { return bits_; }
  unsigned count() const { return count_; }

  bool isCompact() const { return compact_; }
  bool isArray() const { return count_ != 1; }
  bool isFixArray() const { return count_ > 1; }
  bool isVarArray() const { return count_ == 0; }

  friend bool operator==(const FieldMeta& lhs, const FieldMeta& rhs);
  friend bool operator!=(const FieldMeta& lhs, const FieldMeta& rhs) {
    return !(lhs == rhs);
  }

 private:
  std::string name_;
  int tag_{0};
  DataType type_{DataType::Unknown};
  unsigned bits_{0};
  unsigned count_{1};
  bool compact_{false};
};

}  // namespace moko
