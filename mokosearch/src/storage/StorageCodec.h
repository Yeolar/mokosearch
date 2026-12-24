#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "moko/record/RecordMeta.h"
#include "moko/storage/Shard.h"

namespace moko {
namespace storage {

/// Maximum number of postings stored in one posting block. The shard splits
/// overflowing blocks; decoders reject larger blocks.
inline constexpr size_t kMaxPostingBlockEntries = 128;

std::string encodeU64(uint64_t value);
uint64_t decodeU64(std::string_view value);

/// Schema serialization:
/// "MKSC" | version u32 BE | field count u32 BE |
/// (tag u32 BE | type u8 | bits u8 | reserved u16 | count u32 BE |
///  name length u32 BE | name)*
std::string encodeSchema(const RecordMeta& schema);
RecordMeta decodeSchema(std::string_view value);

/// Term dictionary entry: id, document frequency and total frequency.
struct TermEntry {
  uint32_t termId{0};
  uint64_t docFreq{0};
  uint64_t totalFreq{0};
};

std::string encodeTermEntry(const TermEntry& entry);
TermEntry decodeTermEntry(std::string_view value);

/// Posting block payload. `entries` must be ordered by docId and its first
/// entry must have `firstDocId`.
std::string encodePostingBlock(uint64_t firstDocId,
                               const Posting* entries,
                               size_t count);
std::string encodePostingBlock(uint64_t firstDocId,
                               const std::vector<Posting>& entries);
void decodePostingBlock(std::string_view value,
                        uint64_t expectedFirstDocId,
                        std::vector<Posting>* entries);

struct DocTermEntry {
  uint32_t fieldTag{0};
  std::string term;
};

/// Reverse doc->terms payload used to remove old postings on update/delete:
/// varint count | (varint tag | varint term length | term)*. Entries must be
/// sorted by (tag, term) and unique.
std::string encodeDocTerms(const std::vector<DocTermEntry>& entries);
std::vector<DocTermEntry> decodeDocTerms(std::string_view value);

}  // namespace storage
}  // namespace moko
