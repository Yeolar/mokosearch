#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "moko/record/RecordMeta.h"
#include "moko/record/Value.h"
#include "moko/search/Analyzer.h"
#include "moko/storage/Shard.h"

namespace moko {
namespace search {

/// Configuration of one searchable field.
struct FieldOptions {
  std::string name;
  AnalyzerType analyzer{AnalyzerType::Standard};
  /// Positive multiplier applied to BM25 contributions from this field.
  double weight{1.0};
};

/// Search-layer options for a shard.
///
/// The forward record schema is shared with the underlying `Shard`. The
/// primary-key field must be a scalar string field; its value is used as the
/// external document id and is returned in every hit.
///
/// If `fields` is empty, every string-typed schema field except the primary
/// key becomes searchable with `defaultAnalyzer`. Otherwise only the listed
/// fields are searchable.
///
/// Note: the search-layer configuration is not yet persisted in the shard;
/// reopen with the same schema and analyzer/field configuration that was
/// used for indexing.
struct SearchOptions {
  RecordMeta schema;
  std::string primaryKey{"id"};
  std::vector<FieldOptions> fields;
  AnalyzerType defaultAnalyzer{AnalyzerType::Standard};
  /// BM25 term-frequency saturation parameter.
  double k1{1.2};
  /// BM25 document-length normalization parameter in [0, 1].
  double b{0.75};
  /// Multiplier applied to BM25 sums produced by phrase matches.
  double phraseBoost{1.5};
  /// Maximum number of dictionary terms a single prefix expansion may use.
  std::size_t maxPrefixTerms{64};
};

/// One search request. Currently supports a query string, default boolean
/// operator and pagination; filters and explicit sorting are later layers.
struct SearchRequest {
  std::string query;
  /// "or" (default) or "and"; applies between adjacent operands.
  std::string defaultOperator{"or"};
  std::size_t limit{10};
  std::size_t offset{0};
};

/// One ranked hit.
struct SearchHit {
  /// Value of the configured primary-key field.
  std::string id;
  /// Internal document ordinal (stable across updates, not reused).
  uint64_t docId{0};
  double score{0.0};
  /// Full forward record.
  Value fields;
};

/// Response for one search request.
struct SearchResponse {
  /// Number of matching documents before pagination.
  std::size_t total{0};
  std::vector<SearchHit> hits;
  /// Parser and execution warnings (unknown fields, truncated prefixes...).
  std::vector<std::string> warnings;
};

/// High-level lexical search over a shard.
///
/// `SearchEngine` owns a `Shard`, analyzes configured fields when documents
/// are put, and executes parsed queries against the inverted index. Matching
/// is posting-driven; BM25 scoring reads the forward record of matched
/// documents to obtain field lengths. That is correct but intentionally
/// simple for this first semantic layer: persistent field-length statistics
/// and multi-call read snapshots are planned follow-up work.
///
/// Query semantics are described in `moko/search/Query.h` and in the engine
/// documentation. Only one `SearchEngine` may open a path at a time, like
/// `Shard`.
class SearchEngine {
 public:
  SearchEngine(std::string path, SearchOptions options,
               ShardOptions shardOptions = {});
  ~SearchEngine();

  SearchEngine(const SearchEngine&) = delete;
  SearchEngine& operator=(const SearchEngine&) = delete;
  SearchEngine(SearchEngine&&) noexcept;
  SearchEngine& operator=(SearchEngine&&) noexcept;

  /// Inserts or replaces a document. `document` must be an object containing
  /// a non-empty string primary-key field. All searchable fields are
  /// analyzed and written as postings in the same LMDB transaction as the
  /// forward record; old postings are removed automatically.
  ///
  /// Throws std::invalid_argument for malformed documents or searchable
  /// field values of the wrong type.
  void putDocument(const Value& document);

  /// Removes a document and all of its indexed terms. Returns false if the
  /// id does not exist. Throws std::invalid_argument for an empty or
  /// over-long id.
  bool removeDocument(std::string_view id);

  /// Executes a query and returns ranked hits. Matching documents without a
  /// scored term (for example under `*` or a pure NOT query) have score 0
  /// and are ordered by internal doc id after scored hits.
  SearchResponse search(const SearchRequest& request) const;

  std::size_t documentCount() const;
  const SearchOptions& options() const;
  const Shard& shard() const;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace search
}  // namespace moko
