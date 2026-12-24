#include "moko/storage/StorageCodec.h"

#include <limits>
#include <stdexcept>
#include <utility>

#include "moko/base/Varint.h"
#include "moko/storage/Keys.h"

namespace moko {
namespace storage {

namespace {

[[noreturn]] void corrupt(std::string_view what) {
  throw std::runtime_error("moko: corrupt storage value: " + std::string(what));
}

void appendU32(std::string& out, uint32_t value) {
  keys::appendBE32(out, value);
}

uint32_t readU32(const char* data) { return keys::readBE32(data); }

}  // namespace

std::string encodeU64(uint64_t value) {
  std::string out;
  out.reserve(8);
  keys::appendBE64(out, value);
  return out;
}

uint64_t decodeU64(std::string_view value) {
  if (value.size() != 8) corrupt("uint64 value has wrong size");
  return keys::readBE64(value.data());
}

std::string encodeSchema(const RecordMeta& schema) {
  if (schema.size() > std::numeric_limits<uint32_t>::max()) {
    throw std::length_error("moko: schema has too many fields");
  }
  std::string out;
  out.append("MKSC", 4);
  appendU32(out, 1);
  appendU32(out, static_cast<uint32_t>(schema.size()));
  for (const FieldMeta& field : schema) {
    if (field.name().size() > std::numeric_limits<uint32_t>::max() ||
        field.count() > std::numeric_limits<uint32_t>::max() ||
        field.bits() > 255) {
      throw std::length_error("moko: field metadata cannot be serialized");
    }
    appendU32(out, static_cast<uint32_t>(field.tag()));
    out.push_back(static_cast<char>(field.type()));
    out.push_back(static_cast<char>(field.bits()));
    out.push_back(0);
    out.push_back(0);
    appendU32(out, static_cast<uint32_t>(field.count()));
    appendU32(out, static_cast<uint32_t>(field.name().size()));
    out.append(field.name());
  }
  return out;
}

RecordMeta decodeSchema(std::string_view value) {
  if (value.size() < 12 || value.substr(0, 4) != "MKSC") {
    corrupt("invalid schema header");
  }
  const char* data = value.data();
  const size_t size = value.size();
  const uint32_t version = readU32(data + 4);
  if (version != 1) corrupt("unsupported schema version");
  const uint32_t fieldCount = readU32(data + 8);
  size_t cursor = 12;
  if (fieldCount > (size - cursor) / 16) {
    corrupt("truncated schema fields");
  }

  std::vector<FieldMeta> fields;
  fields.reserve(fieldCount);
  for (uint32_t i = 0; i < fieldCount; ++i) {
    if (size - cursor < 16) corrupt("truncated field header");
    const uint32_t tag = readU32(data + cursor);
    const uint8_t rawType = static_cast<uint8_t>(data[cursor + 4]);
    const uint8_t bits = static_cast<uint8_t>(data[cursor + 5]);
    // data[cursor + 6..7] are reserved.
    const uint32_t count = readU32(data + cursor + 8);
    const uint32_t nameLength = readU32(data + cursor + 12);
    cursor += 16;
    if (size - cursor < nameLength) corrupt("truncated field name");
    if (rawType == 0 ||
        rawType > static_cast<uint8_t>(DataType::String)) {
      corrupt("invalid field type");
    }
    std::string name(data + cursor, nameLength);
    cursor += nameLength;
    try {
      fields.emplace_back(std::move(name), static_cast<int>(tag),
                          static_cast<DataType>(rawType), bits, count);
    } catch (const std::exception& error) {
      throw std::runtime_error("moko: corrupt schema: " +
                               std::string(error.what()));
    }
  }
  if (cursor != size) corrupt("trailing bytes in schema");
  try {
    return RecordMeta(std::move(fields));
  } catch (const std::exception& error) {
    throw std::runtime_error("moko: corrupt schema: " +
                             std::string(error.what()));
  }
}

std::string encodeTermEntry(const TermEntry& entry) {
  if (entry.termId == 0) {
    throw std::invalid_argument("moko: invalid term id");
  }
  if (entry.docFreq == 0) {
    throw std::invalid_argument("moko: term document frequency must be positive");
  }
  if (entry.totalFreq < entry.docFreq) {
    throw std::invalid_argument("moko: invalid term frequencies");
  }
  std::string out;
  appendVarint(out, entry.termId);
  appendVarint(out, entry.docFreq);
  appendVarint(out, entry.totalFreq);
  return out;
}

TermEntry decodeTermEntry(std::string_view value) {
  const char* cursor = value.data();
  const char* end = value.data() + value.size();
  uint64_t termId = 0;
  TermEntry entry;
  if (!readVarint(cursor, end, termId) || termId == 0 ||
      termId > std::numeric_limits<uint32_t>::max() ||
      !readVarint(cursor, end, entry.docFreq) ||
      !readVarint(cursor, end, entry.totalFreq) ||
      cursor != end || entry.docFreq == 0 ||
      entry.totalFreq < entry.docFreq) {
    corrupt("invalid term entry");
  }
  entry.termId = static_cast<uint32_t>(termId);
  return entry;
}

std::string encodePostingBlock(uint64_t firstDocId,
                               const Posting* entries,
                               size_t count) {
  if (count == 0) {
    throw std::invalid_argument("moko: posting block must not be empty");
  }
  if (entries == nullptr) {
    throw std::invalid_argument("moko: posting block entries must not be null");
  }
  if (count > kMaxPostingBlockEntries) {
    throw std::invalid_argument("moko: posting block exceeds max entries");
  }
  if (entries[0].docId != firstDocId) {
    throw std::invalid_argument("moko: posting block first doc id mismatch");
  }
  std::string out;
  appendVarint(out, count);
  appendVarint(out, firstDocId);
  uint64_t previousDoc = firstDocId;
  for (size_t i = 0; i < count; ++i) {
    const Posting& posting = entries[i];
    if (i > 0) {
      if (posting.docId <= previousDoc) {
        throw std::invalid_argument("moko: posting doc ids must increase");
      }
      appendVarint(out, posting.docId - previousDoc);
      previousDoc = posting.docId;
    }
    if (posting.frequency == 0) {
      throw std::invalid_argument("moko: posting frequency must be positive");
    }
    appendVarint(out, posting.frequency);
    appendVarint(out, posting.positions.size());
    uint64_t previousPosition = 0;
    for (size_t j = 0; j < posting.positions.size(); ++j) {
      const uint32_t position = posting.positions[j];
      if (j == 0) {
        appendVarint(out, position);
      } else {
        if (position < previousPosition) {
          throw std::invalid_argument("moko: posting positions must be sorted");
        }
        appendVarint(out, position - previousPosition);
      }
      previousPosition = position;
    }
  }
  return out;
}

std::string encodePostingBlock(uint64_t firstDocId,
                               const std::vector<Posting>& entries) {
  return encodePostingBlock(firstDocId, entries.data(), entries.size());
}

void decodePostingBlock(std::string_view value,
                        uint64_t expectedFirstDocId,
                        std::vector<Posting>* entries) {
  const char* cursor = value.data();
  const char* end = value.data() + value.size();
  uint64_t count = 0;
  uint64_t firstDocId = 0;
  if (!readVarint(cursor, end, count) ||
      !readVarint(cursor, end, firstDocId) || firstDocId != expectedFirstDocId ||
      count == 0 || count > static_cast<uint64_t>(end - cursor) / 2 ||
      count > kMaxPostingBlockEntries ||
      count > std::numeric_limits<size_t>::max()) {
    corrupt("invalid posting block");
  }
  std::vector<Posting> decoded;
  decoded.reserve(static_cast<size_t>(count));
  uint64_t previousDoc = firstDocId;
  for (uint64_t i = 0; i < count; ++i) {
    uint64_t docId = firstDocId;
    if (i > 0) {
      uint64_t delta = 0;
      if (!readVarint(cursor, end, delta) || delta == 0 ||
          previousDoc > std::numeric_limits<uint64_t>::max() - delta) {
        corrupt("invalid posting doc id");
      }
      previousDoc += delta;
      docId = previousDoc;
    }
    uint64_t frequency = 0;
    uint64_t positionCount = 0;
    if (!readVarint(cursor, end, frequency) || frequency == 0 ||
        frequency > std::numeric_limits<uint32_t>::max() ||
        !readVarint(cursor, end, positionCount) ||
        positionCount > static_cast<uint64_t>(end - cursor)) {
      corrupt("invalid posting entry");
    }
    Posting posting;
    posting.docId = docId;
    posting.frequency = static_cast<uint32_t>(frequency);
    posting.positions.reserve(static_cast<size_t>(positionCount));
    uint64_t previousPosition = 0;
    for (uint64_t j = 0; j < positionCount; ++j) {
      uint64_t delta = 0;
      if (!readVarint(cursor, end, delta)) {
        corrupt("truncated posting position");
      }
      if (j == 0) {
        if (delta > std::numeric_limits<uint32_t>::max()) {
          corrupt("posting position out of range");
        }
        previousPosition = delta;
      } else {
        if (delta > std::numeric_limits<uint32_t>::max() - previousPosition) {
          corrupt("posting position out of range");
        }
        previousPosition += delta;
      }
      posting.positions.push_back(static_cast<uint32_t>(previousPosition));
    }
    decoded.push_back(std::move(posting));
  }
  if (cursor != end) corrupt("trailing bytes in posting block");
  if (entries != nullptr) *entries = std::move(decoded);
}

std::string encodeDocTerms(const std::vector<DocTermEntry>& entries) {
  std::string out;
  appendVarint(out, entries.size());
  for (size_t i = 0; i < entries.size(); ++i) {
    const DocTermEntry& entry = entries[i];
    if (entry.fieldTag == 0 || entry.fieldTag > 65535) {
      throw std::invalid_argument("moko: invalid doc term field tag");
    }
    if (i > 0) {
      const DocTermEntry& previous = entries[i - 1];
      if (entry.fieldTag < previous.fieldTag ||
          (entry.fieldTag == previous.fieldTag &&
           !(previous.term < entry.term))) {
        throw std::invalid_argument(
            "moko: doc terms must be sorted and unique");
      }
    }
    appendVarint(out, entry.fieldTag);
    appendVarint(out, entry.term.size());
    out.append(entry.term);
  }
  return out;
}

std::vector<DocTermEntry> decodeDocTerms(std::string_view value) {
  const char* cursor = value.data();
  const char* end = value.data() + value.size();
  uint64_t count = 0;
  if (!readVarint(cursor, end, count) ||
      count > static_cast<uint64_t>(end - cursor)) {
    corrupt("invalid doc term count");
  }
  std::vector<DocTermEntry> entries;
  entries.reserve(static_cast<size_t>(count));
  for (uint64_t i = 0; i < count; ++i) {
    uint64_t tag = 0;
    uint64_t length = 0;
    if (!readVarint(cursor, end, tag) || tag == 0 || tag > 65535 ||
        !readVarint(cursor, end, length) ||
        length > static_cast<uint64_t>(end - cursor)) {
      corrupt("invalid doc term entry");
    }
    DocTermEntry entry;
    entry.fieldTag = static_cast<uint32_t>(tag);
    entry.term.assign(cursor, static_cast<size_t>(length));
    cursor += length;
    if (!entries.empty()) {
      const DocTermEntry& previous = entries.back();
      if (entry.fieldTag < previous.fieldTag ||
          (entry.fieldTag == previous.fieldTag &&
           !(previous.term < entry.term))) {
        corrupt("doc terms are not sorted and unique");
      }
    }
    entries.push_back(std::move(entry));
  }
  if (cursor != end) corrupt("trailing bytes in doc terms");
  return entries;
}

}  // namespace storage
}  // namespace moko
