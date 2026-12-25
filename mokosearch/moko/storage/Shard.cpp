#include "moko/storage/Shard.h"

#include <algorithm>
#include <array>
#include <filesystem>
#include <limits>
#include <map>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

#include "moko/storage/Keys.h"
#include "moko/storage/Lmdb.h"
#include "moko/storage/StorageCodec.h"

namespace moko {

namespace {

namespace keys = storage::keys;

constexpr const char* kFormat = "moko-shard-v2";

enum class Dbi : size_t {
  Meta = 0,
  Docs,
  DocIds,
  Postings,
  Terms,
  DocTerms,
  Count,
};

constexpr size_t kDbiCount = static_cast<size_t>(Dbi::Count);
constexpr const char* kDbiNames[kDbiCount] = {
    "meta", "docs", "docids", "postings", "terms", "docterms"};

[[noreturn]] void corruption(const std::string& message) {
  throw std::runtime_error("moko: corrupt shard: " + message);
}

bool startsWith(std::string_view text, std::string_view prefix) {
  return text.size() >= prefix.size() &&
         text.compare(0, prefix.size(), prefix) == 0;
}

struct PreparedTerm {
  std::string termKey;
  uint32_t frequency{0};
  std::vector<uint32_t> positions;
};

struct PreparedDocument {
  std::string id;
  std::string record;
  std::vector<PreparedTerm> terms;
  std::string docTerms;
};

struct TermDelta {
  std::vector<uint64_t> removals;
  std::vector<Posting> additions;
};

struct TermChangeStats {
  uint64_t removedDocs{0};
  uint64_t removedFreq{0};
  uint64_t addedDocs{0};
  uint64_t addedFreq{0};
};

struct TermEvent {
  uint64_t docId{0};
  bool remove{false};
  Posting* addition{nullptr};
};

struct BlockLocation {
  std::string key;
  std::vector<Posting> entries;
};

struct ModifiedBlock {
  std::string key;
  std::vector<Posting> entries;
};

bool parseBlockKey(std::string_view key,
                   uint32_t termId,
                   uint64_t* firstDocId) {
  if (key.size() != 12) return false;
  if (keys::readBE32(key.data()) != termId) return false;
  *firstDocId = keys::readBE64(key.data() + 4);
  return true;
}

/// Locates the block that owns `docId` (the last block whose first doc id is
/// <= docId, or the first block when docId precedes every block) and reports
/// the first doc id of the following block.
bool locateBlockForDoc(MDB_cursor* cursor,
                       uint32_t termId,
                       uint64_t docId,
                       BlockLocation* location,
                       std::optional<uint64_t>* upperBound) {
  const std::string prefix = keys::postingPrefix(termId);
  std::string search = prefix;
  keys::appendBE64(search, docId);
  MDB_val key{search.size(), search.data()};
  MDB_val data{};
  int rc = mdb_cursor_get(cursor, &key, &data, MDB_SET_RANGE);

  auto keyView = [&key]() -> std::string_view {
    return std::string_view(static_cast<const char*>(key.mv_data),
                            key.mv_size);
  };

  std::string targetKey;
  if (rc == 0) {
    const std::string_view found = keyView();
    if (startsWith(found, prefix)) {
      uint64_t firstDocId = 0;
      if (!parseBlockKey(found, termId, &firstDocId)) {
        corruption("malformed posting block key");
      }
      if (firstDocId == docId) {
        targetKey.assign(found);
      } else if (firstDocId > docId) {
        const std::string saved(found);
        rc = mdb_cursor_get(cursor, &key, &data, MDB_PREV);
        if (rc == 0) {
          const std::string_view previous = keyView();
          targetKey = startsWith(previous, prefix) ? std::string(previous)
                                                   : saved;
        } else if (rc == MDB_NOTFOUND) {
          targetKey = saved;
        } else {
          throw std::runtime_error(storage::lmdbError("cursor prev", rc));
        }
      } else {
        corruption("posting blocks are out of order");
      }
    } else {
      rc = mdb_cursor_get(cursor, &key, &data, MDB_PREV);
      if (rc == 0) {
        const std::string_view previous = keyView();
        if (startsWith(previous, prefix)) targetKey.assign(previous);
      } else if (rc != MDB_NOTFOUND) {
        throw std::runtime_error(storage::lmdbError("cursor prev", rc));
      }
    }
  } else if (rc == MDB_NOTFOUND) {
    rc = mdb_cursor_get(cursor, &key, &data, MDB_LAST);
    if (rc == 0) {
      const std::string_view last = keyView();
      if (startsWith(last, prefix)) targetKey.assign(last);
    } else if (rc != MDB_NOTFOUND) {
      throw std::runtime_error(storage::lmdbError("cursor last", rc));
    }
  } else {
    throw std::runtime_error(storage::lmdbError("cursor set range", rc));
  }

  if (targetKey.empty()) return false;

  MDB_val seekKey{targetKey.size(), targetKey.data()};
  MDB_val seekData{};
  rc = mdb_cursor_get(cursor, &seekKey, &seekData, MDB_SET_RANGE);
  if (rc != 0) corruption("posting block disappeared");
  const std::string_view found(
      static_cast<const char*>(seekKey.mv_data), seekKey.mv_size);
  if (found != targetKey) corruption("posting block key mismatch");
  uint64_t firstDocId = 0;
  if (!parseBlockKey(found, termId, &firstDocId)) {
    corruption("malformed posting block key");
  }
  std::vector<Posting> entries;
  storage::decodePostingBlock(
      std::string_view(static_cast<const char*>(seekData.mv_data),
                       seekData.mv_size),
      firstDocId, &entries);

  MDB_val nextKey{0, nullptr};
  MDB_val nextData{0, nullptr};
  rc = mdb_cursor_get(cursor, &nextKey, &nextData, MDB_NEXT);
  std::optional<uint64_t> upper;
  if (rc == 0) {
    const std::string_view next(static_cast<const char*>(nextKey.mv_data),
                                nextKey.mv_size);
    if (startsWith(next, prefix)) {
      uint64_t nextFirstDocId = 0;
      if (!parseBlockKey(next, termId, &nextFirstDocId)) {
        corruption("malformed posting block key");
      }
      upper = nextFirstDocId;
    }
  } else if (rc != MDB_NOTFOUND) {
    throw std::runtime_error(storage::lmdbError("cursor next", rc));
  }

  location->key = std::move(targetKey);
  location->entries = std::move(entries);
  *upperBound = upper;
  return true;
}

struct EncodedBlock {
  std::string key;
  std::string payload;
};

void appendEncodedBlocks(uint32_t termId,
                         const std::vector<Posting>& entries,
                         std::vector<EncodedBlock>* out) {
  if (entries.empty()) return;
  const size_t count = entries.size();
  const size_t chunkCount =
      (count + storage::kMaxPostingBlockEntries - 1) /
      storage::kMaxPostingBlockEntries;
  const size_t perChunk = (count + chunkCount - 1) / chunkCount;
  for (size_t start = 0; start < count; start += perChunk) {
    const size_t end = std::min(count, start + perChunk);
    const Posting* chunk = entries.data() + start;
    out->push_back(EncodedBlock{
        keys::postingBlockKey(termId, chunk->docId),
        storage::encodePostingBlock(chunk->docId, chunk, end - start)});
  }
}

bool samePostingContent(const Posting& lhs, const Posting& rhs) {
  return lhs.docId == rhs.docId && lhs.frequency == rhs.frequency &&
         lhs.positions == rhs.positions;
}

TermChangeStats applyTermChanges(MDB_txn* txn,
                                 MDB_dbi postingsDbi,
                                 uint32_t termId,
                                 const std::vector<uint64_t>& removals,
                                 std::vector<Posting>& additions) {
  std::vector<TermEvent> events;
  events.reserve(removals.size() + additions.size());
  for (const uint64_t docId : removals) {
    events.push_back(TermEvent{docId, true, nullptr});
  }
  for (Posting& posting : additions) {
    events.push_back(TermEvent{posting.docId, false, &posting});
  }
  std::sort(events.begin(), events.end(),
            [](const TermEvent& lhs, const TermEvent& rhs) {
              if (lhs.docId != rhs.docId) return lhs.docId < rhs.docId;
              return lhs.remove && !rhs.remove;
            });

  TermChangeStats stats;
  if (events.empty()) return stats;

  std::vector<ModifiedBlock> modifiedBlocks;
  std::vector<Posting> newEntries;
  size_t eventIndex = 0;
  {
    storage::LmdbCursor cursor(txn, postingsDbi);
    while (eventIndex < events.size()) {
      BlockLocation block;
      std::optional<uint64_t> upper;
      if (!locateBlockForDoc(cursor.get(), termId, events[eventIndex].docId,
                             &block, &upper)) {
        bool hasRemoval = false;
        for (size_t i = eventIndex; i < events.size(); ++i) {
          hasRemoval = hasRemoval || events[i].remove;
        }
        if (hasRemoval) {
          corruption("doc terms and postings disagree");
        }
        for (size_t i = eventIndex; i < events.size(); ++i) {
          Posting& posting = *events[i].addition;
          ++stats.addedDocs;
          if (posting.frequency >
              std::numeric_limits<uint64_t>::max() - stats.addedFreq) {
            throw std::overflow_error("moko: posting statistics overflow");
          }
          stats.addedFreq += posting.frequency;
          newEntries.push_back(std::move(posting));
        }
        eventIndex = events.size();
        break;
      }

      if (upper.has_value() && events[eventIndex].docId >= *upper) {
        corruption("posting block upper bound does not cover event");
      }
      std::vector<Posting> entries = std::move(block.entries);
      bool changed = false;
      const size_t blockStartEvent = eventIndex;
      while (eventIndex < events.size() &&
             (!upper.has_value() || events[eventIndex].docId < *upper)) {
        const TermEvent& event = events[eventIndex];
        auto it = std::lower_bound(
            entries.begin(), entries.end(), event.docId,
            [](const Posting& posting, uint64_t docId) {
              return posting.docId < docId;
            });
        if (event.remove) {
          if (it == entries.end() || it->docId != event.docId) {
            corruption("doc terms and postings disagree for doc " +
                       std::to_string(event.docId));
          }
          // An update often removes and re-adds the same posting. If the
          // replacement is byte-for-byte identical, skip the block mutation;
          // the term statistics delta below is still accounted for.
          if (eventIndex + 1 < events.size() &&
              !events[eventIndex + 1].remove &&
              events[eventIndex + 1].docId == event.docId &&
              events[eventIndex + 1].addition != nullptr &&
              samePostingContent(*it, *events[eventIndex + 1].addition)) {
            if (it->frequency >
                std::numeric_limits<uint64_t>::max() - stats.removedFreq) {
              throw std::overflow_error("moko: posting statistics overflow");
            }
            stats.removedFreq += it->frequency;
            ++stats.removedDocs;
            const uint32_t frequency =
                events[eventIndex + 1].addition->frequency;
            if (frequency >
                std::numeric_limits<uint64_t>::max() - stats.addedFreq) {
              throw std::overflow_error("moko: posting statistics overflow");
            }
            stats.addedFreq += frequency;
            ++stats.addedDocs;
            eventIndex += 2;
            continue;
          }
          if (it->frequency >
              std::numeric_limits<uint64_t>::max() - stats.removedFreq) {
            throw std::overflow_error("moko: posting statistics overflow");
          }
          stats.removedFreq += it->frequency;
          ++stats.removedDocs;
          entries.erase(it);
        } else {
          if (it != entries.end() && it->docId == event.docId) {
            corruption("duplicate posting for doc " +
                       std::to_string(event.docId));
          }
          Posting& addition = *event.addition;
          if (addition.frequency >
              std::numeric_limits<uint64_t>::max() - stats.addedFreq) {
            throw std::overflow_error("moko: posting statistics overflow");
          }
          stats.addedFreq += addition.frequency;
          ++stats.addedDocs;
          entries.insert(it, std::move(addition));
        }
        changed = true;
        ++eventIndex;
      }
      if (eventIndex == blockStartEvent) {
        corruption("posting block made no progress");
      }
      if (changed) {
        modifiedBlocks.push_back(
            ModifiedBlock{std::move(block.key), std::move(entries)});
      }
    }
  }

  if (eventIndex != events.size()) {
    corruption("unprocessed posting changes");
  }

  // Encode all final blocks and apply the net key changes. A modified block
  // whose first posting is unchanged keeps its key, so it is overwritten
  // directly instead of erase + put. Sorting the writes also keeps the
  // posting B-tree updates in key order.
  std::vector<EncodedBlock> finalBlocks;
  for (const ModifiedBlock& block : modifiedBlocks) {
    appendEncodedBlocks(termId, block.entries, &finalBlocks);
  }
  if (!newEntries.empty()) {
    appendEncodedBlocks(termId, newEntries, &finalBlocks);
  }
  std::sort(finalBlocks.begin(), finalBlocks.end(),
            [](const EncodedBlock& lhs, const EncodedBlock& rhs) {
              return lhs.key < rhs.key;
            });
  for (size_t i = 1; i < finalBlocks.size(); ++i) {
    if (finalBlocks[i].key == finalBlocks[i - 1].key) {
      corruption("duplicate posting block key");
    }
  }

  std::vector<std::string> oldKeys;
  oldKeys.reserve(modifiedBlocks.size());
  for (const ModifiedBlock& block : modifiedBlocks) {
    oldKeys.push_back(block.key);
  }
  std::sort(oldKeys.begin(), oldKeys.end());

  for (const EncodedBlock& block : finalBlocks) {
    storage::lmdbPut(txn, postingsDbi, block.key, block.payload);
  }
  size_t newIndex = 0;
  for (const std::string& oldKey : oldKeys) {
    while (newIndex < finalBlocks.size() &&
           finalBlocks[newIndex].key < oldKey) {
      ++newIndex;
    }
    if (newIndex < finalBlocks.size() &&
        finalBlocks[newIndex].key == oldKey) {
      continue;
    }
    if (!storage::lmdbErase(txn, postingsDbi, oldKey)) {
      corruption("failed to replace posting block");
    }
  }
  return stats;
}

}  // namespace

struct Shard::Impl {
  std::string path;
  RecordMeta schema;
  RecordCodec codec;
  storage::LmdbEnv env;
  std::array<MDB_dbi, kDbiCount> handles{};
  size_t maxKeySize{0};
  std::mutex writeMutex;

  Impl(std::string pathValue, RecordMeta schemaValue, ShardOptions options)
      : path(std::move(pathValue)),
        schema(std::move(schemaValue)),
        codec(schema),
        env(path, options.mapSizeBytes, options.maxReaders,
            options.syncWrites) {
    maxKeySize = env.maxKeySize();
    init();
  }

  MDB_dbi dbi(Dbi which) const {
    return handles[static_cast<size_t>(which)];
  }
  MDB_dbi metaDbi() const { return dbi(Dbi::Meta); }
  MDB_dbi docsDbi() const { return dbi(Dbi::Docs); }
  MDB_dbi docIdsDbi() const { return dbi(Dbi::DocIds); }
  MDB_dbi postingsDbi() const { return dbi(Dbi::Postings); }
  MDB_dbi termsDbi() const { return dbi(Dbi::Terms); }
  MDB_dbi docTermsDbi() const { return dbi(Dbi::DocTerms); }

  void checkKey(std::string_view key, const char* what) const {
    if (key.empty()) {
      throw std::invalid_argument(std::string("moko: ") + what +
                                  " key must not be empty");
    }
    if (key.size() > maxKeySize) {
      throw std::invalid_argument(
          std::string("moko: ") + what + " key is too large for LMDB (max " +
          std::to_string(maxKeySize) + " bytes)");
    }
  }

  uint64_t metaU64(MDB_txn* txn, const char* name) const {
    std::string value;
    if (!storage::lmdbGet(txn, metaDbi(), name, &value)) {
      corruption(std::string("missing metadata key '") + name + "'");
    }
    return storage::decodeU64(value);
  }

  void putMetaU64(MDB_txn* txn, const char* name, uint64_t value) const {
    storage::lmdbPut(txn, metaDbi(), name, storage::encodeU64(value));
  }

  void init() {
    storage::LmdbTxn txn(env.get(), true);
    MDB_txn* raw = txn.get();

    MDB_dbi metaHandle{};
    int rc = mdb_dbi_open(raw, kDbiNames[0], 0, &metaHandle);
    if (rc != 0 && rc != MDB_NOTFOUND) {
      throw std::runtime_error(storage::lmdbError("open dbi 'meta'", rc));
    }
    const bool initialized = (rc == 0);
    if (initialized) {
      handles[0] = metaHandle;
      for (size_t i = 1; i < kDbiCount; ++i) {
        const int openRc = mdb_dbi_open(raw, kDbiNames[i], 0, &handles[i]);
        if (openRc != 0) {
          corruption(std::string("cannot open DBI '") + kDbiNames[i] +
                     "': " + mdb_strerror(openRc));
        }
      }
    } else {
      MDB_dbi mainHandle{};
      rc = mdb_dbi_open(raw, nullptr, 0, &mainHandle);
      if (rc != 0) {
        throw std::runtime_error(storage::lmdbError("open main dbi", rc));
      }
      MDB_stat mainStat{};
      rc = mdb_stat(raw, mainHandle, &mainStat);
      if (rc != 0) {
        throw std::runtime_error(storage::lmdbError("stat main dbi", rc));
      }
      if (mainStat.ms_entries != 0) {
        corruption("environment has data but no shard metadata");
      }
      for (size_t i = 0; i < kDbiCount; ++i) {
        storage::lmdbOpenDbi(raw, kDbiNames[i], MDB_CREATE, &handles[i]);
      }
    }

    bool formatExists = false;
    std::string format;
    if (initialized) {
      formatExists = storage::lmdbGet(raw, metaDbi(), "format", &format);
      if (!formatExists) corruption("incomplete shard metadata");
      if (format != kFormat) {
        throw std::runtime_error(
            "moko: unsupported shard format '" + format + "'");
      }
      std::string schemaValue;
      if (!storage::lmdbGet(raw, metaDbi(), "schema", &schemaValue)) {
        corruption("missing stored schema");
      }
      RecordMeta stored;
      try {
        stored = storage::decodeSchema(schemaValue);
      } catch (const std::exception& error) {
        corruption(std::string("invalid stored schema: ") + error.what());
      }
      if (!(stored == schema)) {
        throw std::runtime_error(
            "moko: stored shard schema does not match the provided schema");
      }
      const uint64_t docs = metaU64(raw, "docs");
      const uint64_t next = metaU64(raw, "next");
      const uint64_t nextTermId = metaU64(raw, "nextTermId");
      if (docs > next) corruption("document count exceeds next ordinal");
      if (nextTermId == 0) corruption("invalid next term id");
      txn.commit();
      return;
    }

    for (const Dbi which :
         {Dbi::Meta, Dbi::Docs, Dbi::DocIds, Dbi::Postings, Dbi::Terms,
          Dbi::DocTerms}) {
      MDB_stat stat{};
      const int statRc = mdb_stat(raw, dbi(which), &stat);
      if (statRc != 0) {
        throw std::runtime_error(storage::lmdbError("stat dbi", statRc));
      }
      if (stat.ms_entries != 0) {
        corruption("unexpected data in an uninitialized shard");
      }
    }
    storage::lmdbPut(raw, metaDbi(), "format", kFormat);
    storage::lmdbPut(raw, metaDbi(), "schema", storage::encodeSchema(schema));
    putMetaU64(raw, "docs", 0);
    putMetaU64(raw, "next", 0);
    putMetaU64(raw, "nextTermId", 1);
    txn.commit();
  }

  PreparedDocument prepareDocument(
      std::string_view id,
      const Value& document,
      const std::vector<FieldPostings>& postings) const {
    checkKey(id, "document id");
    PreparedDocument out;
    out.id.assign(id);
    out.record = codec.encode(document);

    struct MergeEntry {
      uint32_t frequency{0};
      std::vector<uint32_t> positions;
    };
    std::map<std::pair<int, std::string>, MergeEntry> merged;
    for (const FieldPostings& field : postings) {
      const FieldMeta* meta = schema.find(field.field);
      if (meta == nullptr) {
        throw std::invalid_argument("moko: unknown postings field '" +
                                    field.field + "'");
      }
      for (const TermPostings& term : field.terms) {
        uint32_t frequency = term.frequency;
        if (frequency == 0) {
          if (term.positions.empty()) {
            throw std::invalid_argument("moko: term '" + term.term +
                                        "' has zero frequency");
          }
          if (term.positions.size() >
              std::numeric_limits<uint32_t>::max()) {
            throw std::invalid_argument("moko: term '" + term.term +
                                        "' has too many positions");
          }
          frequency = static_cast<uint32_t>(term.positions.size());
        }
        const auto key = std::make_pair(meta->tag(), term.term);
        auto it = merged.find(key);
        if (it == merged.end()) {
          MergeEntry entry;
          entry.frequency = frequency;
          entry.positions = term.positions;
          merged.emplace(key, std::move(entry));
        } else {
          const uint64_t sum =
              static_cast<uint64_t>(it->second.frequency) + frequency;
          if (sum > std::numeric_limits<uint32_t>::max()) {
            throw std::invalid_argument("moko: term frequency overflow for '" +
                                        term.term + "'");
          }
          it->second.frequency = static_cast<uint32_t>(sum);
          it->second.positions.insert(it->second.positions.end(),
                                      term.positions.begin(),
                                      term.positions.end());
        }
      }
    }

    out.terms.reserve(merged.size());
    std::vector<storage::DocTermEntry> docTerms;
    docTerms.reserve(merged.size());
    for (auto& item : merged) {
      std::sort(item.second.positions.begin(), item.second.positions.end());
      std::string termKey =
          storage::keys::termKey(item.first.first, item.first.second);
      if (termKey.size() > maxKeySize) {
        throw std::invalid_argument(
            "moko: term '" + item.first.second +
            "' is too large for an LMDB key (max " +
            std::to_string(maxKeySize) + " bytes)");
      }
      PreparedTerm term;
      term.termKey = std::move(termKey);
      term.frequency = item.second.frequency;
      term.positions = std::move(item.second.positions);
      out.terms.push_back(std::move(term));
      docTerms.push_back(storage::DocTermEntry{
          static_cast<uint32_t>(item.first.first), item.first.second});
    }
    out.docTerms = storage::encodeDocTerms(docTerms);
    return out;
  }

  void applyTermChangeMap(MDB_txn* txn,
                          std::map<std::string, TermDelta>& changes,
                          uint64_t& nextTermId,
                          bool& nextTermIdChanged) const {
    for (auto& item : changes) {
      const std::string& termKey = item.first;
      TermDelta& change = item.second;
      std::string_view value;
      const bool exists =
          storage::lmdbGetView(txn, termsDbi(), termKey, &value);
      storage::TermEntry entry;
      if (exists) entry = storage::decodeTermEntry(value);
      if (!exists) {
        if (!change.removals.empty()) {
          corruption("missing term entry for removed postings");
        }
        if (nextTermId > std::numeric_limits<uint32_t>::max()) {
          throw std::overflow_error("moko: term ids exhausted");
        }
        entry.termId = static_cast<uint32_t>(nextTermId);
        ++nextTermId;
        nextTermIdChanged = true;
      }

      const TermChangeStats stats =
          applyTermChanges(txn, postingsDbi(), entry.termId,
                           change.removals, change.additions);
      if (stats.removedDocs != change.removals.size() ||
          stats.addedDocs != change.additions.size()) {
        corruption("term change statistics mismatch");
      }
      if (entry.docFreq < stats.removedDocs ||
          entry.totalFreq < stats.removedFreq) {
        corruption("term statistics underflow");
      }
      const uint64_t baseDf = entry.docFreq - stats.removedDocs;
      if (stats.addedDocs >
          std::numeric_limits<uint64_t>::max() - baseDf) {
        throw std::overflow_error("moko: term statistics overflow");
      }
      const uint64_t newDf = baseDf + stats.addedDocs;
      const uint64_t baseTotal = entry.totalFreq - stats.removedFreq;
      if (stats.addedFreq >
          std::numeric_limits<uint64_t>::max() - baseTotal) {
        throw std::overflow_error("moko: term statistics overflow");
      }
      const uint64_t newTotal = baseTotal + stats.addedFreq;
      if (newDf == 0) {
        if (newTotal != 0) corruption("term statistics do not sum to zero");
        if (exists &&
            !storage::lmdbErase(txn, termsDbi(), termKey)) {
          corruption("failed to remove term entry");
        }
      } else {
        if (newTotal < newDf) corruption("term statistics inconsistent");
        if (!exists || newDf != entry.docFreq ||
            newTotal != entry.totalFreq) {
          entry.docFreq = newDf;
          entry.totalFreq = newTotal;
          storage::lmdbPut(txn, termsDbi(), termKey,
                           storage::encodeTermEntry(entry));
        }
      }
    }
  }

  void applyPreparedBatch(MDB_txn* txn,
                          std::vector<PreparedDocument>& documents,
                          std::vector<std::string>& removals) {
    if (documents.empty() && removals.empty()) return;
    uint64_t docsCount = metaU64(txn, "docs");
    uint64_t nextDoc = metaU64(txn, "next");
    uint64_t nextTermId = metaU64(txn, "nextTermId");
    bool docMetaChanged = false;
    bool nextTermIdChanged = false;
    std::map<std::string, TermDelta> changes;

    for (const std::string& id : removals) {
      std::string_view idValue;
      if (!storage::lmdbGetView(txn, docIdsDbi(), id, &idValue)) continue;
      const uint64_t ordinal = storage::decodeU64(idValue);
      const std::string docKey = storage::keys::docKey(ordinal);
      std::string_view docTermsValue;
      if (!storage::lmdbGetView(txn, docTermsDbi(), docKey, &docTermsValue)) {
        corruption("missing doc terms for doc " + std::to_string(ordinal));
      }
      const auto entries = storage::decodeDocTerms(docTermsValue);
      for (const storage::DocTermEntry& entry : entries) {
        changes[storage::keys::termKey(static_cast<int>(entry.fieldTag),
                                       entry.term)]
            .removals.push_back(ordinal);
      }
      if (!storage::lmdbErase(txn, docsDbi(), docKey)) {
        corruption("docid maps to a missing document");
      }
      if (!storage::lmdbErase(txn, docTermsDbi(), docKey)) {
        corruption("failed to remove doc terms");
      }
      if (!storage::lmdbErase(txn, docIdsDbi(), id)) {
        corruption("failed to remove docid mapping");
      }
      if (docsCount == 0) corruption("document count underflow");
      --docsCount;
      docMetaChanged = true;
    }

    for (PreparedDocument& document : documents) {
      std::string_view idValue;
      uint64_t ordinal = 0;
      const bool exists =
          storage::lmdbGetView(txn, docIdsDbi(), document.id, &idValue);
      if (exists) {
        ordinal = storage::decodeU64(idValue);
        const std::string docKey = storage::keys::docKey(ordinal);
        if (!storage::lmdbHas(txn, docsDbi(), docKey)) {
          corruption("docid maps to a missing document");
        }
        std::string_view oldDocTerms;
        if (!storage::lmdbGetView(txn, docTermsDbi(), docKey, &oldDocTerms)) {
          corruption("missing doc terms for doc " +
                     std::to_string(ordinal));
        }
        const auto oldEntries = storage::decodeDocTerms(oldDocTerms);
        for (const storage::DocTermEntry& old : oldEntries) {
          changes[storage::keys::termKey(static_cast<int>(old.fieldTag),
                                         old.term)]
              .removals.push_back(ordinal);
        }
      } else {
        if (nextDoc == std::numeric_limits<uint64_t>::max()) {
          throw std::overflow_error("moko: document ordinals exhausted");
        }
        if (docsCount == std::numeric_limits<uint64_t>::max()) {
          throw std::overflow_error("moko: document count exhausted");
        }
        ordinal = nextDoc;
        ++nextDoc;
        ++docsCount;
        storage::lmdbPut(txn, docIdsDbi(), document.id,
                         storage::encodeU64(ordinal));
        docMetaChanged = true;
      }

      const std::string docKey = storage::keys::docKey(ordinal);
      storage::lmdbPut(txn, docsDbi(), docKey, document.record);
      storage::lmdbPut(txn, docTermsDbi(), docKey, document.docTerms);
      for (PreparedTerm& term : document.terms) {
        Posting posting;
        posting.docId = ordinal;
        posting.frequency = term.frequency;
        posting.positions = std::move(term.positions);
        changes[std::move(term.termKey)].additions.push_back(
            std::move(posting));
      }
    }

    applyTermChangeMap(txn, changes, nextTermId, nextTermIdChanged);
    if (docMetaChanged) {
      putMetaU64(txn, "docs", docsCount);
      putMetaU64(txn, "next", nextDoc);
    }
    if (nextTermIdChanged) {
      putMetaU64(txn, "nextTermId", nextTermId);
    }
  }
};

Shard::Shard(std::string path, RecordMeta schema, ShardOptions options)
    : impl_(std::make_unique<Impl>(std::move(path), std::move(schema),
                                   options)) {}

Shard::~Shard() = default;
Shard::Shard(Shard&&) noexcept = default;
Shard& Shard::operator=(Shard&&) noexcept = default;

void Shard::upsertDocument(std::string_view id,
                           const Value& document,
                           const std::vector<FieldPostings>& postings) {
  Impl& impl = *impl_;
  PreparedDocument documentValue =
      impl.prepareDocument(id, document, postings);
  std::lock_guard<std::mutex> lock(impl.writeMutex);
  storage::LmdbTxn txn(impl.env.get(), true);
  std::vector<PreparedDocument> documents;
  documents.push_back(std::move(documentValue));
  std::vector<std::string> removals;
  impl.applyPreparedBatch(txn.get(), documents, removals);
  txn.commit();
}

bool Shard::removeDocument(std::string_view id) {
  Impl& impl = *impl_;
  impl.checkKey(id, "document id");

  std::lock_guard<std::mutex> lock(impl.writeMutex);
  storage::LmdbTxn txn(impl.env.get(), true);
  MDB_txn* raw = txn.get();

  std::string_view idValue;
  if (!storage::lmdbGetView(raw, impl.docIdsDbi(), id, &idValue)) {
    return false;
  }
  const uint64_t ordinal = storage::decodeU64(idValue);
  const std::string docKey = storage::keys::docKey(ordinal);
  std::string_view docTermsValue;
  if (!storage::lmdbGetView(raw, impl.docTermsDbi(), docKey,
                            &docTermsValue)) {
    corruption("missing doc terms for doc " + std::to_string(ordinal));
  }
  const auto entries = storage::decodeDocTerms(docTermsValue);
  std::map<std::string, TermDelta> changes;
  for (const storage::DocTermEntry& entry : entries) {
    changes[storage::keys::termKey(static_cast<int>(entry.fieldTag),
                                   entry.term)]
        .removals.push_back(ordinal);
  }
  uint64_t nextTermId = impl.metaU64(raw, "nextTermId");
  bool nextTermIdChanged = false;
  impl.applyTermChangeMap(raw, changes, nextTermId, nextTermIdChanged);

  if (!storage::lmdbErase(raw, impl.docsDbi(), docKey)) {
    corruption("docid maps to a missing document");
  }
  if (!storage::lmdbErase(raw, impl.docTermsDbi(), docKey)) {
    corruption("failed to remove doc terms");
  }
  if (!storage::lmdbErase(raw, impl.docIdsDbi(), id)) {
    corruption("failed to remove docid mapping");
  }
  const uint64_t count = impl.metaU64(raw, "docs");
  if (count == 0) corruption("document count underflow");
  impl.putMetaU64(raw, "docs", count - 1);
  if (nextTermIdChanged) {
    impl.putMetaU64(raw, "nextTermId", nextTermId);
  }
  txn.commit();
  return true;
}

std::optional<StoredDocument> Shard::getDocument(std::string_view id) const {
  Impl& impl = *impl_;
  impl.checkKey(id, "document id");
  storage::LmdbTxn txn(impl.env.get(), false);
  MDB_txn* raw = txn.get();

  std::string_view idValue;
  if (!storage::lmdbGetView(raw, impl.docIdsDbi(), id, &idValue)) {
    return std::nullopt;
  }
  const uint64_t ordinal = storage::decodeU64(idValue);
  std::string_view record;
  if (!storage::lmdbGetView(raw, impl.docsDbi(),
                            storage::keys::docKey(ordinal), &record)) {
    corruption("docid maps to a missing document");
  }
  StoredDocument document;
  document.docId = ordinal;
  document.id.assign(id);
  document.fields = impl.codec.decode(record);
  return document;
}

std::optional<Value> Shard::getDocumentByOrdinal(uint64_t ordinal) const {
  Impl& impl = *impl_;
  storage::LmdbTxn txn(impl.env.get(), false);
  std::string_view record;
  if (!storage::lmdbGetView(txn.get(), impl.docsDbi(),
                            storage::keys::docKey(ordinal), &record)) {
    return std::nullopt;
  }
  return impl.codec.decode(record);
}

std::vector<uint64_t> Shard::listDocumentOrdinals() const {
  Impl& impl = *impl_;
  storage::LmdbTxn txn(impl.env.get(), false);
  storage::LmdbCursor cursor(txn.get(), impl.docsDbi());
  MDB_val key{0, nullptr};
  MDB_val data{0, nullptr};
  int rc = mdb_cursor_get(cursor.get(), &key, &data, MDB_FIRST);
  if (rc != 0 && rc != MDB_NOTFOUND) {
    throw std::runtime_error(storage::lmdbError("cursor first", rc));
  }

  std::vector<uint64_t> result;
  uint64_t last = 0;
  bool haveLast = false;
  while (rc == 0) {
    if (key.mv_size != sizeof(uint64_t)) {
      corruption("malformed document ordinal key");
    }
    const uint64_t ordinal =
        storage::keys::readBE64(static_cast<const char*>(key.mv_data));
    if (haveLast && ordinal <= last) {
      corruption("document ordinals are out of order");
    }
    last = ordinal;
    haveLast = true;
    result.push_back(ordinal);
    rc = mdb_cursor_get(cursor.get(), &key, &data, MDB_NEXT);
    if (rc == MDB_NOTFOUND) break;
    if (rc != 0) {
      throw std::runtime_error(storage::lmdbError("cursor next", rc));
    }
  }
  return result;
}

std::vector<Posting> Shard::getPostings(std::string_view field,
                                        std::string_view term) const {
  Impl& impl = *impl_;
  const FieldMeta* meta = impl.schema.find(field);
  if (meta == nullptr) {
    throw std::invalid_argument("moko: unknown field '" + std::string(field) +
                                "'");
  }
  const std::string termKey = storage::keys::termKey(meta->tag(), term);
  impl.checkKey(termKey, "term");

  storage::LmdbTxn txn(impl.env.get(), false);
  MDB_txn* raw = txn.get();
  std::string termValue;
  if (!storage::lmdbGet(raw, impl.termsDbi(), termKey, &termValue)) {
    return {};
  }
  const storage::TermEntry entry = storage::decodeTermEntry(termValue);
  const std::string prefix = storage::keys::postingPrefix(entry.termId);

  storage::LmdbCursor cursor(raw, impl.postingsDbi());
  MDB_val key{prefix.size(), const_cast<char*>(prefix.data())};
  MDB_val data{0, nullptr};
  int rc = mdb_cursor_get(cursor.get(), &key, &data, MDB_SET_RANGE);
  if (rc != 0 && rc != MDB_NOTFOUND) {
    throw std::runtime_error(storage::lmdbError("cursor set range", rc));
  }

  std::vector<Posting> result;
  result.reserve(static_cast<size_t>(
      std::min<uint64_t>(entry.docFreq, uint64_t{1} << 20)));
  uint64_t lastDoc = 0;
  bool haveLast = false;
  while (rc == 0) {
    const std::string_view found(static_cast<const char*>(key.mv_data),
                                 key.mv_size);
    if (!startsWith(found, prefix)) break;
    uint64_t firstDocId = 0;
    if (!parseBlockKey(found, entry.termId, &firstDocId)) {
      corruption("malformed posting block key");
    }
    std::vector<Posting> blockEntries;
    storage::decodePostingBlock(
        std::string_view(static_cast<const char*>(data.mv_data),
                         data.mv_size),
        firstDocId, &blockEntries);
    for (Posting& posting : blockEntries) {
      if (haveLast && posting.docId <= lastDoc) {
        corruption("postings are out of order");
      }
      lastDoc = posting.docId;
      haveLast = true;
      result.push_back(std::move(posting));
    }
    rc = mdb_cursor_get(cursor.get(), &key, &data, MDB_NEXT);
    if (rc == MDB_NOTFOUND) break;
    if (rc != 0) {
      throw std::runtime_error(storage::lmdbError("cursor next", rc));
    }
  }
  if (result.size() != entry.docFreq) {
    corruption("posting count does not match term statistics");
  }
  return result;
}

std::optional<TermStats> Shard::getTermStats(std::string_view field,
                                             std::string_view term) const {
  Impl& impl = *impl_;
  const FieldMeta* meta = impl.schema.find(field);
  if (meta == nullptr) {
    throw std::invalid_argument("moko: unknown field '" + std::string(field) +
                                "'");
  }
  const std::string key = storage::keys::termKey(meta->tag(), term);
  impl.checkKey(key, "term");
  storage::LmdbTxn txn(impl.env.get(), false);
  std::string value;
  if (!storage::lmdbGet(txn.get(), impl.termsDbi(), key, &value)) {
    return std::nullopt;
  }
  const storage::TermEntry entry = storage::decodeTermEntry(value);
  return TermStats{entry.docFreq, entry.totalFreq};
}

std::vector<TermInfo> Shard::listTerms(std::string_view field,
                                       std::string_view prefix) const {
  Impl& impl = *impl_;
  const FieldMeta* meta = impl.schema.find(field);
  if (meta == nullptr) {
    throw std::invalid_argument("moko: unknown field '" + std::string(field) +
                                "'");
  }
  const std::string scanPrefix =
      storage::keys::termPrefix(meta->tag(), prefix);
  impl.checkKey(scanPrefix, "term prefix");

  storage::LmdbTxn txn(impl.env.get(), false);
  storage::LmdbCursor cursor(txn.get(), impl.termsDbi());
  MDB_val key{scanPrefix.size(), const_cast<char*>(scanPrefix.data())};
  MDB_val data{0, nullptr};
  int rc = mdb_cursor_get(cursor.get(), &key, &data, MDB_SET_RANGE);
  if (rc != 0 && rc != MDB_NOTFOUND) {
    throw std::runtime_error(storage::lmdbError("cursor set range", rc));
  }

  std::vector<TermInfo> result;
  while (rc == 0) {
    const std::string_view found(static_cast<const char*>(key.mv_data),
                                 key.mv_size);
    if (!startsWith(found, scanPrefix)) break;
    int tag = 0;
    std::string term;
    if (!storage::keys::decodeTermKey(found, &tag, &term) ||
        tag != meta->tag()) {
      corruption("malformed term key");
    }
    const storage::TermEntry entry = storage::decodeTermEntry(
        std::string_view(static_cast<const char*>(data.mv_data),
                         data.mv_size));
    TermInfo info;
    info.term = std::move(term);
    info.stats = TermStats{entry.docFreq, entry.totalFreq};
    result.push_back(std::move(info));
    rc = mdb_cursor_get(cursor.get(), &key, &data, MDB_NEXT);
    if (rc == MDB_NOTFOUND) break;
    if (rc != 0) {
      throw std::runtime_error(storage::lmdbError("cursor next", rc));
    }
  }
  return result;
}

void Shard::compactTo(const std::string& destination) const {
  Impl& impl = *impl_;
  namespace fs = std::filesystem;
  const fs::path target(destination);
  std::error_code error;
  const bool exists = fs::exists(target, error);
  if (error) {
    throw std::runtime_error("moko: cannot inspect compaction destination '" +
                             destination + "': " + error.message());
  }
  if (exists) {
    if (!fs::is_directory(target, error) || error) {
      throw std::invalid_argument(
          "moko: compaction destination must be a directory: " +
          destination);
    }
    if (!fs::is_empty(target, error) || error) {
      throw std::invalid_argument(
          "moko: compaction destination must be empty: " + destination);
    }
  } else {
    fs::create_directories(target, error);
    if (error) {
      throw std::runtime_error(
          "moko: cannot create compaction destination '" + destination +
          "': " + error.message());
    }
  }
  std::lock_guard<std::mutex> lock(impl.writeMutex);
  const int rc =
      mdb_env_copy2(impl.env.get(), destination.c_str(), MDB_CP_COMPACT);
  if (rc != 0) {
    throw std::runtime_error(storage::lmdbError("compact environment", rc));
  }
}

size_t Shard::documentCount() const {
  Impl& impl = *impl_;
  storage::LmdbTxn txn(impl.env.get(), false);
  const uint64_t count = impl.metaU64(txn.get(), "docs");
  if (count > std::numeric_limits<size_t>::max()) {
    throw std::overflow_error("moko: document count exceeds size_t");
  }
  return static_cast<size_t>(count);
}

const RecordMeta& Shard::schema() const { return impl_->schema; }

const RecordCodec& Shard::codec() const { return impl_->codec; }

const std::string& Shard::path() const { return impl_->path; }

size_t Shard::maxKeySize() const { return impl_->maxKeySize; }

struct Shard::WriteBatch::Data {
  Shard* shard{nullptr};
  std::vector<PreparedDocument> documents;
  std::vector<std::string> removals;
  std::unordered_set<std::string> ids;
};

Shard::WriteBatch::WriteBatch(Shard& shard) : data_(std::make_unique<Data>()) {
  if (shard.impl_ == nullptr) {
    throw std::logic_error("moko: shard is not open");
  }
  data_->shard = &shard;
}

Shard::WriteBatch::~WriteBatch() = default;
Shard::WriteBatch::WriteBatch(WriteBatch&&) noexcept = default;
Shard::WriteBatch& Shard::WriteBatch::operator=(WriteBatch&&) noexcept =
    default;

void Shard::WriteBatch::upsertDocument(
    std::string_view id,
    const Value& document,
    const std::vector<FieldPostings>& postings) {
  if (data_ == nullptr || data_->shard == nullptr ||
      data_->shard->impl_ == nullptr) {
    throw std::logic_error("moko: write batch has no open shard");
  }
  Impl& impl = *data_->shard->impl_;
  std::string idText(id);
  if (data_->ids.find(idText) != data_->ids.end()) {
    throw std::invalid_argument("moko: duplicate document id in write batch");
  }
  PreparedDocument prepared =
      impl.prepareDocument(id, document, postings);
  data_->ids.insert(std::move(idText));
  data_->documents.push_back(std::move(prepared));
}

void Shard::WriteBatch::removeDocument(std::string_view id) {
  if (data_ == nullptr || data_->shard == nullptr ||
      data_->shard->impl_ == nullptr) {
    throw std::logic_error("moko: write batch has no open shard");
  }
  Impl& impl = *data_->shard->impl_;
  impl.checkKey(id, "document id");
  std::string idText(id);
  if (!data_->ids.insert(idText).second) {
    throw std::invalid_argument("moko: duplicate document id in write batch");
  }
  data_->removals.push_back(std::move(idText));
}

void Shard::WriteBatch::commit() {
  if (data_ == nullptr || data_->shard == nullptr ||
      data_->shard->impl_ == nullptr) {
    throw std::logic_error("moko: write batch has no open shard");
  }
  if (data_->documents.empty() && data_->removals.empty()) return;
  Impl& impl = *data_->shard->impl_;
  std::vector<PreparedDocument> documents;
  std::vector<std::string> removals;
  documents.swap(data_->documents);
  removals.swap(data_->removals);
  data_->ids.clear();
  std::lock_guard<std::mutex> lock(impl.writeMutex);
  storage::LmdbTxn txn(impl.env.get(), true);
  impl.applyPreparedBatch(txn.get(), documents, removals);
  txn.commit();
}

}  // namespace moko
