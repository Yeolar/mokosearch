#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include "moko/record/RecordMeta.h"

namespace moko {

/// Resolved placement of one field in a record buffer.
struct FieldLayout {
  int tag{0};
  bool compact{false};

  size_t byteOffset{0};
  size_t byteSize{0};
  size_t itemByteSize{0};

  size_t bitOffset{0};
  size_t bitSize{0};
  size_t itemBitSize{0};
};

/// Resolved binary layout of a record.
///
/// The buffer consists of, in order:
///   1. byte-addressed fields (raw scalars, fixed raw arrays, arena offsets);
///   2. bit-packed fields (bools and compact integers), padded to 8 bytes;
///   3. one presence bit per field tag (bit 0 is unused).
/// String and variable-array fields store a 1-based arena block id in an
/// int64 slot; the blocks themselves live outside this buffer.
class RecordLayout {
 public:
  explicit RecordLayout(const RecordMeta& meta);

  int maxTag() const { return maxTag_; }
  size_t bufferSize() const { return bufferSize_; }
  size_t bitAreaOffset() const { return bitAreaOffset_; }
  size_t bitAreaSize() const { return bitAreaSize_; }
  size_t hasOffset() const { return hasOffset_; }

  bool hasLayout(int tag) const;
  const FieldLayout& field(int tag) const;

  bool hasField(const void* buf, int tag) const;
  void setHasField(void* buf, int tag, bool present) const;

  /// Bit access inside the bit-packed area, `width` <= 64.
  ///
  /// The bit area is a stream of 64-bit little-endian words where the first
  /// field starts at the most significant bit of the first word. A field's
  /// most significant bit comes first in the stream; a field may cross a
  /// word boundary.
  static uint64_t readBits(const uint8_t* base,
                           size_t bitOffset,
                           unsigned width);
  static void writeBits(uint8_t* base,
                        size_t bitOffset,
                        unsigned width,
                        uint64_t value);

 private:
  int maxTag_{0};
  std::vector<FieldLayout> blocks_;
  size_t bitAreaOffset_{0};
  size_t bitAreaSize_{0};
  size_t hasOffset_{0};
  size_t bufferSize_{0};
};

}  // namespace moko
