#include "moko/storage/Keys.h"

#include <stdexcept>
#include <utility>

namespace moko {
namespace storage {
namespace keys {

namespace {

void appendEscaped(std::string& out, std::string_view raw) {
  for (const unsigned char c : raw) {
    if (c == 0x00) {
      out.push_back('\x00');
      out.push_back('\x01');
    } else {
      out.push_back(static_cast<char>(c));
    }
  }
}

}  // namespace

void appendBE32(std::string& out, uint32_t value) {
  out.push_back(static_cast<char>((value >> 24) & 0xff));
  out.push_back(static_cast<char>((value >> 16) & 0xff));
  out.push_back(static_cast<char>((value >> 8) & 0xff));
  out.push_back(static_cast<char>(value & 0xff));
}

void appendBE64(std::string& out, uint64_t value) {
  for (int shift = 56; shift >= 0; shift -= 8) {
    out.push_back(static_cast<char>((value >> shift) & 0xff));
  }
}

uint32_t readBE32(const char* data) {
  const auto* bytes = reinterpret_cast<const uint8_t*>(data);
  return (static_cast<uint32_t>(bytes[0]) << 24) |
         (static_cast<uint32_t>(bytes[1]) << 16) |
         (static_cast<uint32_t>(bytes[2]) << 8) |
         static_cast<uint32_t>(bytes[3]);
}

uint64_t readBE64(const char* data) {
  const auto* bytes = reinterpret_cast<const uint8_t*>(data);
  uint64_t value = 0;
  for (size_t i = 0; i < 8; ++i) {
    value = (value << 8) | bytes[i];
  }
  return value;
}

std::string docKey(uint64_t ordinal) {
  std::string key;
  key.reserve(8);
  appendBE64(key, ordinal);
  return key;
}

std::string fieldPrefix(int tag) {
  if (tag < 1) throw std::invalid_argument("moko: invalid field tag");
  std::string key;
  key.reserve(4);
  appendBE32(key, static_cast<uint32_t>(tag));
  return key;
}

std::string termKey(int tag, std::string_view term) {
  std::string key = fieldPrefix(tag);
  appendEscaped(key, term);
  key.append("\x00\x00", 2);
  return key;
}

std::string postingPrefix(uint32_t termId) {
  if (termId == 0) throw std::invalid_argument("moko: invalid term id");
  std::string key;
  key.reserve(4);
  appendBE32(key, termId);
  return key;
}

std::string postingBlockKey(uint32_t termId, uint64_t firstDocId) {
  std::string key = postingPrefix(termId);
  appendBE64(key, firstDocId);
  return key;
}

std::string termPrefix(int tag, std::string_view prefix) {
  std::string key = fieldPrefix(tag);
  appendEscaped(key, prefix);
  return key;
}

bool decodeTermKey(std::string_view key, int* tag, std::string* term) {
  if (key.size() < 6) return false;
  const uint32_t rawTag = readBE32(key.data());
  if (rawTag == 0 || rawTag > 65535) return false;
  std::string parsed;
  size_t i = 4;
  bool terminated = false;
  while (i < key.size()) {
    const uint8_t c = static_cast<uint8_t>(key[i++]);
    if (c != 0x00) {
      parsed.push_back(static_cast<char>(c));
      continue;
    }
    if (i >= key.size()) return false;
    const uint8_t next = static_cast<uint8_t>(key[i++]);
    if (next == 0x00) {
      terminated = true;
      break;
    }
    if (next == 0x01) {
      parsed.push_back('\0');
      continue;
    }
    return false;
  }
  if (!terminated || i != key.size()) return false;
  if (tag != nullptr) *tag = static_cast<int>(rawTag);
  if (term != nullptr) *term = std::move(parsed);
  return true;
}

}  // namespace keys
}  // namespace storage
}  // namespace moko
