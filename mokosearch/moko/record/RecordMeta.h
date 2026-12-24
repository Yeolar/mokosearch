#pragma once

#include <cstddef>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#include "moko/record/FieldMeta.h"

namespace moko {

/// Ordered collection of field metadata: the forward-record schema.
///
/// Field order and tags determine the binary layout, so two metas are equal
/// only when every field matches in order.
class RecordMeta {
 public:
  using Fields = std::vector<FieldMeta>;
  using const_iterator = Fields::const_iterator;

  RecordMeta() = default;
  explicit RecordMeta(Fields fields);

  RecordMeta& add(FieldMeta meta);
  /// Adds a field with the next free tag (`maxTag() + 1`).
  RecordMeta& addField(std::string name,
                       DataType type,
                       unsigned bits = 0,
                       unsigned count = 1);

  const FieldMeta* find(std::string_view name) const;
  const FieldMeta* findByTag(int tag) const;

  const Fields& fields() const { return fields_; }
  size_t size() const { return fields_.size(); }
  bool empty() const { return fields_.empty(); }
  int maxTag() const { return maxTag_; }

  const_iterator begin() const { return fields_.begin(); }
  const_iterator end() const { return fields_.end(); }

  friend bool operator==(const RecordMeta& lhs, const RecordMeta& rhs);
  friend bool operator!=(const RecordMeta& lhs, const RecordMeta& rhs) {
    return !(lhs == rhs);
  }

 private:
  Fields fields_;
  std::map<std::string, size_t, std::less<>> nameIndex_;
  std::map<int, size_t> tagIndex_;
  int maxTag_{0};
};

}  // namespace moko
