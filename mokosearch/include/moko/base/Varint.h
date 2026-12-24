#pragma once

#include <cstdint>
#include <string>

namespace moko {

/// Appends an unsigned LEB128 varint to `out`.
inline void appendVarint(std::string& out, uint64_t value) {
  while (value >= 0x80) {
    out.push_back(static_cast<char>((value & 0x7f) | 0x80));
    value >>= 7;
  }
  out.push_back(static_cast<char>(value));
}

/// Reads a canonical unsigned LEB128 varint from [p, end). Advances `p` only
/// on success and rejects truncated, overflowing and overlong encodings.
inline bool readVarint(const char*& p, const char* end, uint64_t& value) {
  const char* cursor = p;
  uint64_t result = 0;
  for (unsigned i = 0; i < 10; ++i) {
    if (cursor == end) return false;
    const uint8_t byte = static_cast<uint8_t>(*cursor++);
    if (i == 9 && (byte & 0xfe) != 0) return false;
    result |= static_cast<uint64_t>(byte & 0x7f) << (7 * i);
    if ((byte & 0x80) == 0) {
      if (i > 0 && byte == 0) return false;
      p = cursor;
      value = result;
      return true;
    }
  }
  return false;
}

}  // namespace moko
