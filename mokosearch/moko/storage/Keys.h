#pragma once

#include <cstdint>
#include <string>
#include <string_view>

namespace moko {
namespace storage {
namespace keys {

void appendBE32(std::string& out, uint32_t value);
void appendBE64(std::string& out, uint64_t value);
uint32_t readBE32(const char* data);
uint64_t readBE64(const char* data);

/// Internal doc ordinal key (uint64 BE), used by `docs` and `docterms`.
std::string docKey(uint64_t ordinal);

/// Field tag prefix: exact key prefix of a field in the dictionary.
std::string fieldPrefix(int tag);

/// Complete term key: tag | escaped(term) | 0x00 0x00.
std::string termKey(int tag, std::string_view term);

/// Prefix of all posting blocks of a term: term id (uint32 BE).
std::string postingPrefix(uint32_t termId);

/// Posting block key: term id (uint32 BE) | first doc id (uint64 BE).
std::string postingBlockKey(uint32_t termId, uint64_t firstDocId);

/// Dictionary scan prefix for terms starting with `prefix`:
/// tag | escaped(prefix), without the terminator.
std::string termPrefix(int tag, std::string_view prefix);

/// Parses a complete term key. Returns false on malformed input.
bool decodeTermKey(std::string_view key, int* tag, std::string* term);

}  // namespace keys
}  // namespace storage
}  // namespace moko
