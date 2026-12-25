#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "moko/record/RecordCodec.h"
#include "moko/record/RecordMeta.h"
#include "moko/record/Value.h"

namespace moko {

struct ShardOptions {
  /// LMDB map size requested for this process (default 1 GiB). For a new
  /// shard this is the initial map size; for an existing shard it is used
  /// only when it is larger than the persisted map size. A map is never
  /// shrunk. A map-size increase is persisted on disk by the next successful
  /// write transaction; reopening without a write uses the previous size.
  size_t mapSizeBytes = size_t{1} << 30;
  /// Maximum number of concurrent reader slots (threads) in the environment.
  size_t maxReaders = 126;
  /// When false, LMDB opens with MDB_NOSYNC: commits are not fsynced and
  /// recent writes may be lost after a crash. Useful for bulk imports that
  /// have their own checkpoint/recovery strategy.
  bool syncWrites = true;
};

/// Inverted-index input for one term before the store assigns the doc id.
struct TermPostings {
  /// Arbitrary bytes; an empty term is a valid key.
  std::string term;
  /// 0 means "use positions.size()"; a real posting must end up with a
  /// positive frequency.
  uint32_t frequency{0};
  std::vector<uint32_t> positions;
};

/// Inverted-index input for one field. Terms may repeat; the store merges
/// duplicates by summing their frequencies and concatenating their positions.
struct FieldPostings {
  std::string field;
  std::vector<TermPostings> terms;
};

/// One stored posting. `docId` is the internal document ordinal.
struct Posting {
  uint64_t docId{0};
  uint32_t frequency{0};
  std::vector<uint32_t> positions;
};

struct TermStats {
  uint64_t docFreq{0};
  uint64_t totalFreq{0};
};

struct TermInfo {
  std::string term;
  TermStats stats;
};

struct StoredDocument {
  uint64_t docId{0};
  std::string id;
  Value fields;
};

/// One LMDB environment containing a forward store and an inverted store.
///
/// Forward:
///   docids[external id] -> internal doc ordinal (uint64 BE)
///   docs[ordinal (uint64 BE)] -> MKR1 record
///
/// Inverted:
///   terms[field tag BE | escaped term | 0x00 0x00] -> id/df/totalFreq
///   postings[term id BE | first doc id BE] -> delta-encoded posting block
///   docterms[ordinal BE] -> unique (field tag, term) pairs of that document
///
/// Posting lists are split into blocks of sorted postings. A block's key
/// starts with the first doc id it contains.
///
/// `docterms` makes upsert/remove independent of the analyzer that produced
/// the postings. A document upsert replaces the forward record, removes the
/// old postings, writes the new postings and updates document counts in one
/// LMDB write transaction. Only one Shard may open a given path per process.
class Shard {
 public:
  /// Buffers document upserts/removals and applies them atomically in one
  /// LMDB write transaction at commit().
  ///
  /// An external id may appear at most once in a batch. commit() consumes the
  /// buffered operations: after a successful commit the batch is empty and
  /// can be reused; if commit() throws, the buffered operations are dropped
  /// too (the LMDB transaction is rolled back). A batch borrows its Shard:
  /// it must be committed or destroyed before the Shard is moved, move-
  /// assigned or destroyed; moving a Shard invalidates outstanding batches.
  class WriteBatch {
   public:
    explicit WriteBatch(Shard& shard);
    ~WriteBatch();

    WriteBatch(const WriteBatch&) = delete;
    WriteBatch& operator=(const WriteBatch&) = delete;
    WriteBatch(WriteBatch&&) noexcept;
    WriteBatch& operator=(WriteBatch&&) noexcept;

    /// Buffers an upsert. Validation and record/posting encoding happen here,
    /// not at commit(), so a bad document fails without touching the shard.
    void upsertDocument(std::string_view id,
                        const Value& document,
                        const std::vector<FieldPostings>& postings = {});

    /// Buffers a document removal. A missing external id is ignored, like
    /// Shard::removeDocument() returning false.
    void removeDocument(std::string_view id);

    /// Applies all buffered operations atomically. The Shard must outlive the
    /// batch.
    void commit();

   private:
    struct Data;
    std::unique_ptr<Data> data_;
  };

  Shard(std::string path, RecordMeta schema, ShardOptions options = {});
  ~Shard();

  Shard(const Shard&) = delete;
  Shard& operator=(const Shard&) = delete;
  Shard(Shard&&) noexcept;
  Shard& operator=(Shard&&) noexcept;

  /// Atomically inserts or replaces a document and its postings.
  ///
  /// The external id maps to a stable internal ordinal: replacing a document
  /// keeps its old ordinal. Old postings are found through `docterms`.
  /// Throws std::invalid_argument for an empty or over-long id, an invalid
  /// document, unknown fields or invalid postings.
  void upsertDocument(std::string_view id,
                      const Value& document,
                      const std::vector<FieldPostings>& postings = {});

  /// Removes a document, its forward record, postings, term stats and id
  /// mapping in one transaction. Returns false when a valid id does not
  /// exist; an empty or over-long id throws std::invalid_argument.
  bool removeDocument(std::string_view id);

  /// Returns the forward record decoded into a `Value`. Decoding reads the
  /// mapped record in place; the returned fields own their strings and do not
  /// reference LMDB memory. Throws std::invalid_argument for an empty or
  /// over-long id.
  std::optional<StoredDocument> getDocument(std::string_view id) const;

  /// Returns the forward record stored under an internal document ordinal,
  /// such as the `docId` values returned in postings. The external id is not
  /// stored in the record itself; use `getDocument(id)` if it is needed.
  std::optional<Value> getDocumentByOrdinal(uint64_t ordinal) const;

  /// Lists all live internal document ordinals in ascending order. Ordinals
  /// are stable across updates and are not reused after removal.
  std::vector<uint64_t> listDocumentOrdinals() const;

  /// Returns the postings of a term ordered by internal doc id.
  std::vector<Posting> getPostings(std::string_view field,
                                   std::string_view term) const;
  std::optional<TermStats> getTermStats(std::string_view field,
                                        std::string_view term) const;
  /// Lists terms of a field starting with `prefix`, in lexicographic order.
  std::vector<TermInfo> listTerms(std::string_view field,
                                  std::string_view prefix = {}) const;

  /// Writes a compacted copy of the environment to an empty (or not yet
  /// existing) directory. The current shard is not changed; reopen the copy
  /// to use it. Writers in this process are blocked during the copy, readers
  /// may continue. The copy is not fsynced by this call; fsync the resulting
  /// `data.mdb` (and its directory) if it is used as a crash-durable backup.
  /// If the copy fails, a partially written destination may need to be
  /// cleared before retrying.
  void compactTo(const std::string& destination) const;

  size_t documentCount() const;

  const RecordMeta& schema() const;
  const RecordCodec& codec() const;
  const std::string& path() const;
  /// LMDB's key-size limit for this environment.
  size_t maxKeySize() const;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace moko
