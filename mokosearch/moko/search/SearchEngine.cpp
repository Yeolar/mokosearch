#include "moko/search/SearchEngine.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "moko/record/DataType.h"
#include "moko/record/FieldMeta.h"
#include "moko/search/Query.h"

namespace moko {
namespace search {
namespace {

constexpr uint64_t kArrayPositionGap = 1024;

struct ResolvedField {
  std::string name;
  AnalyzerType analyzer{AnalyzerType::Standard};
  double weight{1.0};
  bool array{false};
  bool fixed{false};
  size_t fixedCount{0};
};

struct StatsSnapshot {
  size_t docCount{0};
  std::vector<double> avgLengths;
};

struct DocEntry {
  Value fields;
  std::vector<int64_t> lengths;
};

using ScoreMap = std::unordered_map<uint64_t, double>;

std::string primaryKeyOf(const Value& document, const std::string& key) {
  if (!document.isObject()) {
    throw std::invalid_argument("moko: document must be an object");
  }
  const Value* value = document.find(key);
  if (value == nullptr || value->isNull() || !value->isString() ||
      value->asString().empty()) {
    throw std::invalid_argument(
        "moko: document requires a non-empty string primary key field '" +
        key + "'");
  }
  return value->asString();
}

void appendFieldTokens(const ResolvedField& field, const Value& document,
                       std::vector<Token>* out) {
  const Value* value = document.find(field.name);
  if (value == nullptr || value->isNull()) {
    return;
  }
  if (!field.array) {
    if (!value->isString()) {
      throw std::invalid_argument("moko: searchable field '" + field.name +
                                  "' must be a string");
    }
    const size_t base = out->size();
    for (Token& token : analyze(value->asString(), field.analyzer)) {
      const size_t position = base + token.position;
      if (position > std::numeric_limits<uint32_t>::max()) {
        throw std::invalid_argument("moko: analyzed positions overflow for field '" +
                                    field.name + "'");
      }
      token.position = static_cast<uint32_t>(position);
      out->push_back(std::move(token));
    }
    return;
  }

  if (!value->isArray()) {
    throw std::invalid_argument("moko: searchable field '" + field.name +
                                "' must be an array of strings");
  }
  const Value::Array& array = value->asArray();
  const size_t count =
      field.fixed ? std::min(array.size(), field.fixedCount) : array.size();
  uint64_t positionBase = 0;
  for (size_t i = 0; i < count; ++i) {
    const Value& element = array[i];
    if (element.isNull()) {
      positionBase += kArrayPositionGap;
      continue;
    }
    if (!element.isString()) {
      throw std::invalid_argument("moko: searchable field '" + field.name +
                                  "' must be an array of strings");
    }
    std::vector<Token> tokens = analyze(element.asString(), field.analyzer);
    const size_t emitted = tokens.size();
    for (Token& token : tokens) {
      const uint64_t position = positionBase + token.position;
      if (position > std::numeric_limits<uint32_t>::max()) {
        throw std::invalid_argument("moko: analyzed positions overflow for field '" +
                                    field.name + "'");
      }
      token.position = static_cast<uint32_t>(position);
      out->push_back(std::move(token));
    }
    positionBase += emitted + kArrayPositionGap;
  }
}

size_t fieldTokenCount(const ResolvedField& field, const Value& document) {
  std::vector<Token> tokens;
  appendFieldTokens(field, document, &tokens);
  return tokens.size();
}

std::vector<ResolvedField> resolveFields(const SearchOptions& options) {
  const FieldMeta* primary = options.schema.find(options.primaryKey);
  if (primary == nullptr) {
    throw std::invalid_argument("moko: primary key field '" +
                                options.primaryKey +
                                "' is not in the schema");
  }
  if (primary->type() != DataType::String || primary->isArray()) {
    throw std::invalid_argument(
        "moko: primary key field '" + options.primaryKey +
        "' must be a scalar string field");
  }
  if (!std::isfinite(options.k1) || options.k1 < 0.0) {
    throw std::invalid_argument("moko: k1 must be finite and non-negative");
  }
  if (!std::isfinite(options.b) || options.b < 0.0 || options.b > 1.0) {
    throw std::invalid_argument("moko: b must be finite and in [0, 1]");
  }
  if (!std::isfinite(options.phraseBoost) || options.phraseBoost < 0.0) {
    throw std::invalid_argument(
        "moko: phraseBoost must be finite and non-negative");
  }
  if (options.maxPrefixTerms == 0) {
    throw std::invalid_argument("moko: maxPrefixTerms must be positive");
  }

  std::vector<ResolvedField> resolved;
  auto addField = [&](const FieldMeta& meta, AnalyzerType analyzer,
                      double weight) {
    ResolvedField field;
    field.name = meta.name();
    field.analyzer = analyzer;
    field.weight = weight;
    field.array = meta.isArray();
    field.fixed = meta.isFixArray();
    field.fixedCount = field.fixed ? meta.count() : 0;
    resolved.push_back(std::move(field));
  };

  if (options.fields.empty()) {
    for (const FieldMeta& meta : options.schema.fields()) {
      if (meta.type() == DataType::String &&
          meta.name() != options.primaryKey) {
        addField(meta, options.defaultAnalyzer, 1.0);
      }
    }
    return resolved;
  }

  std::unordered_set<std::string> seen;
  for (const FieldOptions& fieldOptions : options.fields) {
    if (!seen.insert(fieldOptions.name).second) {
      throw std::invalid_argument("moko: duplicate searchable field '" +
                                  fieldOptions.name + "'");
    }
    const FieldMeta* meta = options.schema.find(fieldOptions.name);
    if (meta == nullptr) {
      throw std::invalid_argument("moko: searchable field '" +
                                  fieldOptions.name +
                                  "' is not in the schema");
    }
    if (meta->type() != DataType::String) {
      throw std::invalid_argument("moko: searchable field '" +
                                  fieldOptions.name +
                                  "' must have string type");
    }
    if (!std::isfinite(fieldOptions.weight) ||
        fieldOptions.weight <= 0.0) {
      throw std::invalid_argument("moko: searchable field '" +
                                  fieldOptions.name +
                                  "' weight must be positive and finite");
    }
    addField(*meta, fieldOptions.analyzer, fieldOptions.weight);
  }
  return resolved;
}

class Executor {
 public:
  Executor(const SearchOptions& options,
           const std::vector<ResolvedField>& fields,
           const std::unordered_map<std::string, size_t>& fieldIndexes,
           const Shard& shard, StatsSnapshot stats,
           std::vector<std::string>* warnings)
      : options_(options),
        fields_(fields),
        fieldIndexes_(fieldIndexes),
        shard_(shard),
        stats_(std::move(stats)),
        warnings_(warnings) {}

  ScoreMap evaluate(const QueryNode& node) { return evaluateNode(node); }

  const DocEntry* document(uint64_t ordinal) { return getDocument(ordinal); }

 private:
  void warn(std::string message) {
    if (warnings_ != nullptr) {
      warnings_->push_back(std::move(message));
    }
  }

  const std::vector<uint64_t>& allOrdinals() {
    if (!allOrdinals_.has_value()) {
      allOrdinals_ = shard_.listDocumentOrdinals();
    }
    return *allOrdinals_;
  }

  DocEntry* getDocument(uint64_t ordinal) {
    auto it = documents_.find(ordinal);
    if (it != documents_.end()) {
      return &it->second;
    }
    std::optional<Value> fields = shard_.getDocumentByOrdinal(ordinal);
    if (!fields.has_value()) {
      return nullptr;
    }
    DocEntry entry;
    entry.fields = std::move(*fields);
    entry.lengths.assign(fields_.size(), -1);
    return &documents_.emplace(ordinal, std::move(entry)).first->second;
  }

  std::optional<size_t> fieldLength(uint64_t ordinal, size_t fieldIndex) {
    DocEntry* doc = getDocument(ordinal);
    if (doc == nullptr) {
      return std::nullopt;
    }
    int64_t& cached = doc->lengths[fieldIndex];
    if (cached < 0) {
      cached = static_cast<int64_t>(
          fieldTokenCount(fields_[fieldIndex], doc->fields));
    }
    return static_cast<size_t>(cached);
  }

  double bm25Score(size_t fieldIndex, uint64_t tf, uint64_t df,
                   uint64_t docLength) const {
    if (tf == 0 || df == 0) {
      return 0.0;
    }
    const double n = std::max(static_cast<double>(stats_.docCount),
                              static_cast<double>(df));
    const double idf =
        std::log(1.0 + (n - static_cast<double>(df) + 0.5) /
                           (static_cast<double>(df) + 0.5));
    const double avgdl = std::max(1.0, stats_.avgLengths[fieldIndex]);
    const double tfValue = static_cast<double>(tf);
    const double dl = static_cast<double>(docLength);
    const double denominator =
        tfValue + options_.k1 *
                      (1.0 - options_.b + options_.b * dl / avgdl);
    return idf * tfValue * (options_.k1 + 1.0) / denominator;
  }

  void addTermScores(size_t fieldIndex, std::string_view term,
                     ScoreMap* result) {
    const ResolvedField& field = fields_[fieldIndex];
    const std::optional<TermStats> stats =
        shard_.getTermStats(field.name, term);
    if (!stats.has_value() || stats->docFreq == 0) {
      return;
    }
    const std::vector<Posting> postings =
        shard_.getPostings(field.name, term);
    for (const Posting& posting : postings) {
      const std::optional<size_t> length =
          fieldLength(posting.docId, fieldIndex);
      if (!length.has_value()) {
        continue;
      }
      const double score =
          field.weight *
          bm25Score(fieldIndex, posting.frequency, stats->docFreq, *length);
      if (score > 0.0) {
        (*result)[posting.docId] += score;
      }
    }
  }

  void addPrefixScores(size_t fieldIndex, std::string_view prefix,
                       ScoreMap* result) {
    const ResolvedField& field = fields_[fieldIndex];
    std::vector<TermInfo> terms = shard_.listTerms(field.name, prefix);
    if (terms.empty()) {
      return;
    }
    const size_t matched = terms.size();
    if (matched > options_.maxPrefixTerms) {
      terms.resize(options_.maxPrefixTerms);
      warn("prefix '" + std::string(prefix) + "' on field '" + field.name +
           "' matched " + std::to_string(matched) +
           " terms; using the first " +
           std::to_string(options_.maxPrefixTerms));
    }
    for (const TermInfo& term : terms) {
      addTermScores(fieldIndex, term.term, result);
    }
  }

  std::vector<size_t> targetFields(const QueryNode& node) {
    if (!node.field.empty()) {
      const auto it = fieldIndexes_.find(node.field);
      if (it != fieldIndexes_.end()) {
        return {it->second};
      }
      if (options_.schema.find(node.field) != nullptr) {
        warn(std::string("field '") + node.field + "' is not searchable");
      } else {
        warn(std::string("unknown field '") + node.field + "'");
      }
      return {};
    }
    std::vector<size_t> result(fields_.size());
    for (size_t i = 0; i < result.size(); ++i) {
      result[i] = i;
    }
    if (result.empty()) {
      warn("no searchable fields configured");
    }
    return result;
  }

  ScoreMap evaluateNode(const QueryNode& node) {
    switch (node.type) {
      case QueryNodeType::MatchAll:
        return evaluateMatchAll(node);
      case QueryNodeType::MatchNone:
        return {};
      case QueryNodeType::Term:
        return evaluateTerm(node);
      case QueryNodeType::Phrase:
        return evaluatePhrase(node);
      case QueryNodeType::And:
        return evaluateAnd(node);
      case QueryNodeType::Or:
        return evaluateOr(node);
      case QueryNodeType::Not:
        return evaluateNot(node);
    }
    return {};
  }

  ScoreMap evaluateMatchAll(const QueryNode& node) {
    ScoreMap result;
    const std::vector<uint64_t>& ordinals = allOrdinals();
    if (node.field.empty()) {
      result.reserve(ordinals.size());
      for (uint64_t ordinal : ordinals) {
        result.emplace(ordinal, 0.0);
      }
      return result;
    }
    if (options_.schema.find(node.field) == nullptr) {
      warn(std::string("unknown field '") + node.field + "'");
      return result;
    }
    for (uint64_t ordinal : ordinals) {
      const DocEntry* doc = document(ordinal);
      if (doc == nullptr) {
        continue;
      }
      const Value* value = doc->fields.find(node.field);
      if (value != nullptr && !value->isNull()) {
        result.emplace(ordinal, 0.0);
      }
    }
    return result;
  }

  ScoreMap evaluateTerm(const QueryNode& node) {
    ScoreMap result;
    for (size_t fieldIndex : targetFields(node)) {
      const ResolvedField& field = fields_[fieldIndex];
      for (const Token& token : analyze(node.text, field.analyzer)) {
        if (node.prefix) {
          addPrefixScores(fieldIndex, token.term, &result);
        } else {
          addTermScores(fieldIndex, token.term, &result);
        }
      }
    }
    return result;
  }

  ScoreMap evaluatePhrase(const QueryNode& node) {
    ScoreMap result;
    for (size_t fieldIndex : targetFields(node)) {
      const ResolvedField& field = fields_[fieldIndex];
      const std::vector<Token> tokens = analyze(node.text, field.analyzer);
      if (tokens.empty()) {
        continue;
      }
      ScoreMap fieldScores;
      if (tokens.size() == 1) {
        addTermScores(fieldIndex, tokens[0].term, &fieldScores);
      } else {
        const size_t tokenCount = tokens.size();
        std::vector<std::vector<Posting>> postings(tokenCount);
        std::vector<TermStats> termStats(tokenCount);
        bool possible = true;
        for (size_t i = 0; i < tokenCount; ++i) {
          const std::optional<TermStats> stats =
              shard_.getTermStats(field.name, tokens[i].term);
          if (!stats.has_value() || stats->docFreq == 0) {
            possible = false;
            break;
          }
          termStats[i] = *stats;
          postings[i] = shard_.getPostings(field.name, tokens[i].term);
          if (postings[i].empty()) {
            possible = false;
            break;
          }
        }
        if (!possible) {
          continue;
        }

        std::vector<std::unordered_map<uint64_t, const Posting*>> byDoc(
            tokenCount);
        for (size_t i = 0; i < tokenCount; ++i) {
          byDoc[i].reserve(postings[i].size());
          for (const Posting& posting : postings[i]) {
            byDoc[i].emplace(posting.docId, &posting);
          }
        }
        size_t base = 0;
        for (size_t i = 1; i < tokenCount; ++i) {
          if (postings[i].size() < postings[base].size()) {
            base = i;
          }
        }

        for (const Posting& candidate : postings[base]) {
          bool present = true;
          for (size_t i = 0; i < tokenCount; ++i) {
            if (byDoc[i].find(candidate.docId) == byDoc[i].end()) {
              present = false;
              break;
            }
          }
          if (!present) {
            continue;
          }
          bool matched = false;
          for (uint32_t basePosition : candidate.positions) {
            bool ok = true;
            for (size_t i = 0; i < tokenCount; ++i) {
              const int64_t target =
                  static_cast<int64_t>(basePosition) +
                  static_cast<int64_t>(i) - static_cast<int64_t>(base);
              if (target < 0 ||
                  target > std::numeric_limits<uint32_t>::max()) {
                ok = false;
                break;
              }
              const Posting* posting = byDoc[i].find(candidate.docId)->second;
              if (!std::binary_search(posting->positions.begin(),
                                      posting->positions.end(),
                                      static_cast<uint32_t>(target))) {
                ok = false;
                break;
              }
            }
            if (ok) {
              matched = true;
              break;
            }
          }
          if (!matched) {
            continue;
          }
          const std::optional<size_t> length =
              fieldLength(candidate.docId, fieldIndex);
          if (!length.has_value()) {
            continue;
          }
          double score = 0.0;
          for (size_t i = 0; i < tokenCount; ++i) {
            const Posting* posting = byDoc[i].find(candidate.docId)->second;
            score += field.weight *
                     bm25Score(fieldIndex, posting->frequency,
                               termStats[i].docFreq, *length);
          }
          fieldScores[candidate.docId] += score;
        }
      }
      for (const auto& entry : fieldScores) {
        result[entry.first] += entry.second * options_.phraseBoost;
      }
    }
    return result;
  }

  ScoreMap evaluateAnd(const QueryNode& node) {
    if (node.children.empty()) {
      return {};
    }
    ScoreMap result = evaluateNode(*node.children[0]);
    for (size_t i = 1; i < node.children.size(); ++i) {
      const ScoreMap right = evaluateNode(*node.children[i]);
      ScoreMap merged;
      merged.reserve(std::min(result.size(), right.size()));
      for (const auto& entry : result) {
        const auto it = right.find(entry.first);
        if (it != right.end()) {
          merged.emplace(entry.first, entry.second + it->second);
        }
      }
      result = std::move(merged);
    }
    return result;
  }

  ScoreMap evaluateOr(const QueryNode& node) {
    ScoreMap result;
    for (const auto& child : node.children) {
      const ScoreMap part = evaluateNode(*child);
      for (const auto& entry : part) {
        result[entry.first] += entry.second;
      }
    }
    return result;
  }

  ScoreMap evaluateNot(const QueryNode& node) {
    if (node.children.empty()) {
      return {};
    }
    const ScoreMap child = evaluateNode(*node.children[0]);
    const std::vector<uint64_t>& ordinals = allOrdinals();
    ScoreMap result;
    result.reserve(ordinals.size());
    for (uint64_t ordinal : ordinals) {
      if (child.find(ordinal) == child.end()) {
        result.emplace(ordinal, 0.0);
      }
    }
    return result;
  }

  const SearchOptions& options_;
  const std::vector<ResolvedField>& fields_;
  const std::unordered_map<std::string, size_t>& fieldIndexes_;
  const Shard& shard_;
  StatsSnapshot stats_;
  std::vector<std::string>* warnings_;
  std::map<uint64_t, DocEntry> documents_;
  std::optional<std::vector<uint64_t>> allOrdinals_;
};

}  // namespace

struct SearchEngine::Impl {
  SearchOptions options;
  std::vector<ResolvedField> fields;
  std::unordered_map<std::string, size_t> fieldIndexes;
  std::unique_ptr<Shard> shard;
  mutable std::mutex statsMutex;
  mutable bool statsValid{false};
  mutable StatsSnapshot stats;

  Impl(std::string path, SearchOptions opts, ShardOptions shardOptions)
      : options(std::move(opts)),
        fields(resolveFields(options)),
        shard(std::make_unique<Shard>(std::move(path), options.schema,
                                      shardOptions)) {
    fieldIndexes.reserve(fields.size());
    for (size_t i = 0; i < fields.size(); ++i) {
      fieldIndexes.emplace(fields[i].name, i);
    }
  }

  StatsSnapshot statsSnapshot() const {
    std::lock_guard<std::mutex> lock(statsMutex);
    if (!statsValid) {
      StatsSnapshot next;
      next.docCount = shard->documentCount();
      next.avgLengths.assign(fields.size(), 1.0);
      for (size_t i = 0; i < fields.size(); ++i) {
        const std::vector<TermInfo> terms = shard->listTerms(fields[i].name);
        double total = 0.0;
        for (const TermInfo& term : terms) {
          total += static_cast<double>(term.stats.totalFreq);
        }
        if (next.docCount > 0 && total > 0.0) {
          next.avgLengths[i] =
              total / static_cast<double>(next.docCount);
        }
      }
      stats = std::move(next);
      statsValid = true;
    }
    return stats;
  }

  void invalidateStats() {
    std::lock_guard<std::mutex> lock(statsMutex);
    statsValid = false;
  }

  void putDocument(const Value& document) {
    const std::string id = primaryKeyOf(document, options.primaryKey);
    std::vector<FieldPostings> postings;
    postings.reserve(fields.size());
    for (const ResolvedField& field : fields) {
      std::vector<Token> tokens;
      appendFieldTokens(field, document, &tokens);
      if (tokens.empty()) {
        continue;
      }
      std::map<std::string, std::vector<uint32_t>> positions;
      for (const Token& token : tokens) {
        positions[token.term].push_back(token.position);
      }
      FieldPostings fieldPostings;
      fieldPostings.field = field.name;
      fieldPostings.terms.reserve(positions.size());
      for (auto& entry : positions) {
        TermPostings term;
        term.term = std::move(entry.first);
        term.frequency = static_cast<uint32_t>(entry.second.size());
        term.positions = std::move(entry.second);
        fieldPostings.terms.push_back(std::move(term));
      }
      postings.push_back(std::move(fieldPostings));
    }
    shard->upsertDocument(id, document, postings);
    invalidateStats();
  }

  bool removeDocument(std::string_view id) {
    const bool removed = shard->removeDocument(id);
    if (removed) {
      invalidateStats();
    }
    return removed;
  }
};

SearchEngine::SearchEngine(std::string path, SearchOptions options,
                           ShardOptions shardOptions)
    : impl_(std::make_unique<Impl>(std::move(path), std::move(options),
                                   shardOptions)) {}

SearchEngine::~SearchEngine() = default;
SearchEngine::SearchEngine(SearchEngine&&) noexcept = default;
SearchEngine& SearchEngine::operator=(SearchEngine&&) noexcept = default;

void SearchEngine::putDocument(const Value& document) {
  impl_->putDocument(document);
}

bool SearchEngine::removeDocument(std::string_view id) {
  return impl_->removeDocument(id);
}

SearchResponse SearchEngine::search(const SearchRequest& request) const {
  Impl& impl = *impl_;
  ParsedQuery parsed = parseQuery(request.query, request.defaultOperator);
  SearchResponse response;
  response.warnings = std::move(parsed.warnings);
  StatsSnapshot stats = impl.statsSnapshot();
  Executor executor(impl.options, impl.fields, impl.fieldIndexes, *impl.shard,
                    std::move(stats), &response.warnings);
  ScoreMap scores = executor.evaluate(*parsed.root);

  struct Ranked {
    uint64_t docId{0};
    double score{0.0};
  };
  std::vector<Ranked> ranked;
  ranked.reserve(scores.size());
  for (const auto& entry : scores) {
    ranked.push_back(Ranked{entry.first, entry.second});
  }
  std::sort(ranked.begin(), ranked.end(), [](const Ranked& lhs,
                                             const Ranked& rhs) {
    if (lhs.score > rhs.score) {
      return true;
    }
    if (lhs.score < rhs.score) {
      return false;
    }
    return lhs.docId < rhs.docId;
  });
  response.total = ranked.size();
  if (request.limit == 0 || request.offset >= ranked.size()) {
    return response;
  }

  const size_t remaining = ranked.size() - request.offset;
  const size_t count = std::min(request.limit, remaining);
  for (size_t i = request.offset; i < request.offset + count; ++i) {
    const DocEntry* doc = executor.document(ranked[i].docId);
    if (doc == nullptr) {
      response.warnings.push_back(
          "matched document " + std::to_string(ranked[i].docId) +
          " disappeared during search");
      continue;
    }
    const Value* idValue = doc->fields.find(impl.options.primaryKey);
    if (idValue == nullptr || !idValue->isString() ||
        idValue->asString().empty()) {
      response.warnings.push_back(
          "matched document " + std::to_string(ranked[i].docId) +
          " has no valid primary key");
      continue;
    }
    SearchHit hit;
    hit.id = idValue->asString();
    hit.docId = ranked[i].docId;
    hit.score = ranked[i].score;
    hit.fields = doc->fields;
    response.hits.push_back(std::move(hit));
  }
  return response;
}

std::size_t SearchEngine::documentCount() const {
  return impl_->shard->documentCount();
}

const SearchOptions& SearchEngine::options() const {
  return impl_->options;
}

const Shard& SearchEngine::shard() const {
  return *impl_->shard;
}

}  // namespace search
}  // namespace moko
