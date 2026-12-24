#pragma once

#include <string>
#include <string_view>

#include "moko/record/RecordLayout.h"
#include "moko/record/RecordMeta.h"
#include "moko/record/Value.h"

namespace moko {

/// Encodes/decodes one forward record.
///
/// The stored value envelope is:
///
///   "MKR1" | record_size u32 | block_count u32 | record | blocks...
///
/// Each block is `size u32 | payload`. The fixed record buffer is laid out by
/// RecordLayout; string or variable-array fields reference 1-based arena
/// blocks from int64 slots.
class RecordCodec {
 public:
  inline static constexpr char kMagic[4] = {'M', 'K', 'R', '1'};

  explicit RecordCodec(RecordMeta schema);

  const RecordMeta& schema() const { return schema_; }
  const RecordLayout& layout() const { return layout_; }

  /// Encodes an object document. Null/missing fields stay unset.
  /// Unknown field names and scalar type mismatches are rejected.
  std::string encode(const Value& document) const;

  /// Decodes a record. Fields absent from the record become null values.
  /// `value` may be a borrowed buffer (for example an LMDB mapped value):
  /// decoding parses it in place and copies only the field data into the
  /// returned Value, which owns all of its strings.
  Value decode(std::string_view value) const;

 private:
  RecordMeta schema_;
  RecordLayout layout_;
};

}  // namespace moko
