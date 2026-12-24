#include "moko/storage/Shard.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <map>
#include <random>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

using Clock = std::chrono::steady_clock;
using namespace moko;

struct Options {
  size_t docs = 5000;
  size_t vocab = 50000;
  size_t tokens = 24;
  size_t titleTokens = 4;
  size_t docQueries = 2000;
  size_t termLookups = 5000;
  size_t postingsIters = 10;
  size_t listIters = 5;
  size_t updates = 200;
  size_t deletes = 100;
  size_t batchSize = 500;
  uint64_t seed = 12345;
  std::string mode = "seq";
  std::string updateMode;
  std::string workdir = "bench-data";
  bool keep = false;
  bool force = false;
  bool syncWrites = true;
  bool compact = false;
  bool updateSame = false;
};

[[noreturn]] void usage(const char* message) {
  if (message[0] != '\0') {
    std::cerr << "moko-bench: " << message << "\n";
  }
  std::cerr << "usage: moko-bench [--docs N] [--vocab N] [--tokens N] "
               "[--title-tokens N]\n"
               "                  [--doc-queries N] [--term-lookups N] "
               "[--postings-iters N]\n"
               "                  [--list-iters N] [--updates N] "
               "[--deletes N]\n"
               "                  [--batch-size N] [--mode seq|batch] "
               "[--update-mode seq|batch]\n"
               "                  [--update-same] [--seed N] [--sync 0|1] "
               "[--compact]\n"
               "                  [--workdir PATH] [--keep] [--force] [--help]\n"
               "  --mode controls indexing and deletes; --update-mode controls\n"
               "  updates (default: --mode). --update-same reapplies the original\n"
               "  document and postings unchanged.\n"
               "  --workdir defaults to bench-data and is deleted at the start\n"
               "  of a run; an existing non-empty directory requires --force.\n"
               "  Without --keep the workdir is removed after the run.\n";
  std::exit(message[0] == '\0' ? 0 : 2);
}

size_t parseSize(const char* text, const char* name) {
  try {
    size_t consumed = 0;
    const std::string value(text);
    const unsigned long long parsed = std::stoull(value, &consumed);
    if (consumed != value.size()) {
      usage((std::string("invalid value for ") + name).c_str());
    }
    return static_cast<size_t>(parsed);
  } catch (const std::exception&) {
    usage((std::string("invalid value for ") + name).c_str());
  }
}

uint64_t parseU64(const char* text, const char* name) {
  try {
    size_t consumed = 0;
    const std::string value(text);
    const unsigned long long parsed = std::stoull(value, &consumed);
    if (consumed != value.size()) {
      usage((std::string("invalid value for ") + name).c_str());
    }
    return static_cast<uint64_t>(parsed);
  } catch (const std::exception&) {
    usage((std::string("invalid value for ") + name).c_str());
  }
}

Options parseOptions(int argc, char** argv) {
  Options options;
  for (int i = 1; i < argc; ++i) {
    const std::string_view arg(argv[i]);
    auto next = [&](const char* name) -> const char* {
      if (i + 1 >= argc) {
        usage((std::string("missing value for ") + name).c_str());
      }
      return argv[++i];
    };
    if (arg == "--help" || arg == "-h") {
      usage("");
    } else if (arg == "--docs") {
      options.docs = parseSize(next("--docs"), "--docs");
    } else if (arg == "--vocab") {
      options.vocab = parseSize(next("--vocab"), "--vocab");
    } else if (arg == "--tokens") {
      options.tokens = parseSize(next("--tokens"), "--tokens");
    } else if (arg == "--title-tokens") {
      options.titleTokens = parseSize(next("--title-tokens"), "--title-tokens");
    } else if (arg == "--doc-queries") {
      options.docQueries = parseSize(next("--doc-queries"), "--doc-queries");
    } else if (arg == "--term-lookups") {
      options.termLookups = parseSize(next("--term-lookups"), "--term-lookups");
    } else if (arg == "--postings-iters") {
      options.postingsIters =
          parseSize(next("--postings-iters"), "--postings-iters");
    } else if (arg == "--list-iters") {
      options.listIters = parseSize(next("--list-iters"), "--list-iters");
    } else if (arg == "--updates") {
      options.updates = parseSize(next("--updates"), "--updates");
    } else if (arg == "--deletes") {
      options.deletes = parseSize(next("--deletes"), "--deletes");
    } else if (arg == "--batch-size") {
      options.batchSize = parseSize(next("--batch-size"), "--batch-size");
    } else if (arg == "--seed") {
      options.seed = parseU64(next("--seed"), "--seed");
    } else if (arg == "--sync") {
      const size_t value = parseSize(next("--sync"), "--sync");
      if (value > 1) usage("--sync must be 0 or 1");
      options.syncWrites = (value != 0);
    } else if (arg == "--mode") {
      options.mode = next("--mode");
    } else if (arg == "--update-mode") {
      options.updateMode = next("--update-mode");
    } else if (arg == "--update-same") {
      options.updateSame = true;
    } else if (arg == "--workdir") {
      options.workdir = next("--workdir");
    } else if (arg == "--keep") {
      options.keep = true;
    } else if (arg == "--force") {
      options.force = true;
    } else if (arg == "--compact") {
      options.compact = true;
    } else {
      usage((std::string("unknown option: ") + std::string(arg)).c_str());
    }
  }
  if (options.docs == 0) usage("--docs must be positive");
  if (options.vocab == 0) usage("--vocab must be positive");
  if (options.tokens < 4) usage("--tokens must be at least 4");
  if (options.postingsIters == 0) usage("--postings-iters must be positive");
  if (options.listIters == 0) usage("--list-iters must be positive");
  if (options.batchSize == 0) usage("--batch-size must be positive");
  if (options.updates > options.docs) options.updates = options.docs;
  if (options.deletes > options.docs) options.deletes = options.docs;
  if (options.mode != "seq" && options.mode != "batch") {
    usage((std::string("unsupported mode: ") + options.mode).c_str());
  }
  if (options.updateMode.empty()) options.updateMode = options.mode;
  if (options.updateMode != "seq" && options.updateMode != "batch") {
    usage((std::string("unsupported update mode: ") + options.updateMode)
              .c_str());
  }
  return options;
}

RecordMeta makeSchema() {
  RecordMeta schema;
  schema.addField("id", DataType::String);
  schema.addField("title", DataType::String);
  schema.addField("body", DataType::String);
  schema.addField("views", DataType::Int64);
  schema.addField("published", DataType::Bool);
  schema.addField("tags", DataType::String, 0, 0);
  return schema;
}

uint64_t splitmix64(uint64_t value) {
  value += 0x9e3779b97f4a7c15ULL;
  value = (value ^ (value >> 30)) * 0xbf58476d1ce4e5b9ULL;
  value = (value ^ (value >> 27)) * 0x94d049bb133111ebULL;
  return value ^ (value >> 31);
}

std::vector<std::string> makeVocab(size_t size) {
  std::vector<std::string> vocab;
  vocab.reserve(size);
  for (size_t i = 1; i <= size; ++i) {
    std::string term = "t";
    const std::string number = std::to_string(i);
    if (number.size() < 6) term.append(6 - number.size(), '0');
    term += number;
    vocab.push_back(std::move(term));
  }
  return vocab;
}

std::vector<std::string> makeBodyTokens(size_t index,
                                        int variant,
                                        uint64_t seed,
                                        const std::vector<std::string>& vocab,
                                        size_t tokenCount) {
  std::mt19937_64 rng(splitmix64(seed ^ (static_cast<uint64_t>(index) *
                                           0x9e3779b97f4a7c15ULL) ^
                                 (static_cast<uint64_t>(variant + 1) *
                                  0xd1b54a32d192ed03ULL)));
  std::vector<std::string> tokens;
  tokens.reserve(tokenCount);
  tokens.push_back("common");
  if (index % 2 == 0) tokens.push_back("frequent");
  if (index % 64 == 0) tokens.push_back("medium");
  if (index % 4096 == 0) tokens.push_back("rare");
  while (tokens.size() < tokenCount) {
    if (rng() % 100 < 5) {
      tokens.push_back("hot" + std::to_string(rng() % 4));
    } else {
      tokens.push_back(vocab[static_cast<size_t>(rng() % vocab.size())]);
    }
  }
  return tokens;
}

std::vector<std::string> makeTitleTokens(size_t index,
                                         int variant,
                                         uint64_t seed,
                                         const std::vector<std::string>& vocab,
                                         size_t tokenCount) {
  std::mt19937_64 rng(splitmix64(seed ^ 0x243f6a8885a308d3ULL ^
                                 (static_cast<uint64_t>(index) *
                                  0x9e3779b97f4a7c15ULL) ^
                                 (static_cast<uint64_t>(variant + 1) *
                                  0x94d049bb133111ebULL)));
  std::vector<std::string> tokens;
  tokens.reserve(tokenCount);
  for (size_t i = 0; i < tokenCount; ++i) {
    tokens.push_back(vocab[static_cast<size_t>(rng() % vocab.size())]);
  }
  return tokens;
}

std::string joinTokens(const std::vector<std::string>& tokens) {
  std::string text;
  for (size_t i = 0; i < tokens.size(); ++i) {
    if (i != 0) text.push_back(' ');
    text += tokens[i];
  }
  return text;
}

FieldPostings makeFieldPostings(const std::string& field,
                                const std::vector<std::string>& tokens) {
  std::map<std::string, std::vector<uint32_t>> positions;
  for (size_t i = 0; i < tokens.size(); ++i) {
    positions[tokens[i]].push_back(static_cast<uint32_t>(i));
  }
  FieldPostings postings;
  postings.field = field;
  postings.terms.reserve(positions.size());
  for (auto& item : positions) {
    TermPostings term;
    term.term = item.first;
    term.frequency = static_cast<uint32_t>(item.second.size());
    term.positions = std::move(item.second);
    postings.terms.push_back(std::move(term));
  }
  return postings;
}

struct BenchDoc {
  std::string id;
  Value document;
  std::vector<FieldPostings> postings;
  size_t termCount = 0;
  size_t tokenCount = 0;
};

BenchDoc makeBenchDoc(size_t index,
                      int variant,
                      const Options& options,
                      const std::vector<std::string>& vocab) {
  const std::vector<std::string> titleTokens =
      makeTitleTokens(index, variant, options.seed, vocab, options.titleTokens);
  const std::vector<std::string> bodyTokens =
      makeBodyTokens(index, variant, options.seed, vocab, options.tokens);

  BenchDoc doc;
  doc.id = "doc-" + std::to_string(index);
  doc.document = Value::object({
      {"id", doc.id},
      {"title", joinTokens(titleTokens)},
      {"body", joinTokens(bodyTokens)},
      {"views", static_cast<int64_t>(index)},
      {"published", (index % 2) == 0},
      {"tags", Value::array({"tag" + std::to_string(index % 10),
                             "group" + std::to_string(index % 5)})},
  });
  doc.postings.reserve(2);
  FieldPostings title = makeFieldPostings("title", titleTokens);
  doc.termCount += title.terms.size();
  doc.tokenCount += titleTokens.size();
  doc.postings.push_back(std::move(title));
  FieldPostings body = makeFieldPostings("body", bodyTokens);
  doc.termCount += body.terms.size();
  doc.tokenCount += bodyTokens.size();
  doc.postings.push_back(std::move(body));
  return doc;
}

double secondsSince(Clock::time_point start) {
  return std::chrono::duration<double>(Clock::now() - start).count();
}

void printConfig(const Options& options) {
  std::cout << "config docs=" << options.docs
            << " vocab=" << options.vocab
            << " tokens=" << options.tokens
            << " title_tokens=" << options.titleTokens
            << " mode=" << options.mode
            << " update_mode=" << options.updateMode
            << " update_same=" << (options.updateSame ? 1 : 0)
            << " batch_size=" << options.batchSize
            << " seed=" << options.seed
            << " sync=" << (options.syncWrites ? 1 : 0)
            << " compact=" << (options.compact ? 1 : 0)
            << " workdir=" << options.workdir << "\n";
}

ShardOptions makeShardOptions(const Options& options) {
  ShardOptions shardOptions;
  shardOptions.syncWrites = options.syncWrites;
  return shardOptions;
}

void printStorageSize(const std::filesystem::path& path, const char* label) {
  const uintmax_t bytes =
      std::filesystem::file_size(path / "data.mdb");
  std::cout << label << " bytes=" << bytes
            << " mib=" << std::fixed << std::setprecision(3)
            << (static_cast<double>(bytes) / (1024.0 * 1024.0)) << "\n";
}

}  // namespace

int main(int argc, char** argv) {
  const Options options = parseOptions(argc, argv);
  printConfig(options);
  std::cout << std::fixed << std::setprecision(3);

  const Clock::time_point corpusStart = Clock::now();
  const std::vector<std::string> vocab = makeVocab(options.vocab);
  std::vector<BenchDoc> corpus;
  corpus.reserve(options.docs);
  size_t totalTermEntries = 0;
  size_t totalTokenCount = 0;
  for (size_t i = 0; i < options.docs; ++i) {
    corpus.push_back(makeBenchDoc(i, 0, options, vocab));
    totalTermEntries += corpus.back().termCount;
    totalTokenCount += corpus.back().tokenCount;
  }
  std::cout << "corpus generation_s=" << secondsSince(corpusStart)
            << " docs=" << corpus.size()
            << " term_entries=" << totalTermEntries
            << " tokens=" << totalTokenCount << "\n";

  std::vector<BenchDoc> updateDocs;
  if (options.updates > 0) {
    updateDocs.reserve(options.updates);
    for (size_t i = 0; i < options.updates; ++i) {
      const size_t index =
          static_cast<size_t>((static_cast<uint64_t>(i) * options.docs) /
                              options.updates);
      if (options.updateSame) {
        updateDocs.push_back(corpus[index]);
      } else {
        updateDocs.push_back(makeBenchDoc(index, 1, options, vocab));
      }
    }
  }
  std::vector<std::string> deleteIds;
  if (options.deletes > 0) {
    deleteIds.reserve(options.deletes);
    for (size_t i = 0; i < options.deletes; ++i) {
      deleteIds.push_back(corpus[options.docs - 1 - i].id);
    }
  }

  const std::filesystem::path workdir(options.workdir);
  std::error_code error;
  const bool workdirExists = std::filesystem::exists(workdir, error);
  if (error) {
    std::cerr << "cannot inspect workdir: " << error.message() << "\n";
    return 1;
  }
  if (workdirExists) {
    if (!std::filesystem::is_directory(workdir, error)) {
      if (error) {
        std::cerr << "cannot inspect workdir: " << error.message() << "\n";
        return 1;
      }
      std::cerr << "moko-bench: workdir is not a directory: "
                << options.workdir << "\n";
      return 1;
    }
    const bool empty = std::filesystem::is_empty(workdir, error);
    if (error) {
      std::cerr << "cannot inspect workdir: " << error.message() << "\n";
      return 1;
    }
    if (!empty && !options.force) {
      std::cerr << "moko-bench: workdir is not empty; remove it or pass "
                   "--force: "
                << options.workdir << "\n";
      return 1;
    }
  }
  std::filesystem::remove_all(workdir, error);
  if (error) {
    std::cerr << "cannot remove workdir: " << error.message() << "\n";
    return 1;
  }

  Clock::time_point start = Clock::now();
  auto shard = std::make_unique<Shard>(options.workdir, makeSchema(),
                                       makeShardOptions(options));
  std::cout << "open initial_ms=" << (secondsSince(start) * 1000.0) << "\n";

  start = Clock::now();
  if (options.mode == "seq") {
    for (const BenchDoc& doc : corpus) {
      shard->upsertDocument(doc.id, doc.document, doc.postings);
    }
  } else {
    Shard::WriteBatch batch(*shard);
    for (size_t startIndex = 0; startIndex < corpus.size();
         startIndex += options.batchSize) {
      const size_t endIndex =
          std::min(corpus.size(), startIndex + options.batchSize);
      for (size_t i = startIndex; i < endIndex; ++i) {
        batch.upsertDocument(corpus[i].id, corpus[i].document,
                             corpus[i].postings);
      }
      batch.commit();
    }
  }
  const double indexSeconds = secondsSince(start);
  std::cout << "index mode=" << options.mode
            << " docs=" << corpus.size()
            << " batch_size=" << options.batchSize
            << " seconds=" << indexSeconds
            << " docs_per_sec=" << (static_cast<double>(corpus.size()) /
                                    indexSeconds)
            << " shard_docs=" << shard->documentCount() << "\n";

  std::mt19937_64 rng(splitmix64(options.seed ^ 0xa5a5a5a5a5a5a5a5ULL));
  std::vector<size_t> docIndices;
  docIndices.reserve(options.docQueries);
  for (size_t i = 0; i < options.docQueries; ++i) {
    docIndices.push_back(static_cast<size_t>(rng() % options.docs));
  }
  size_t foundDocs = 0;
  size_t checksum = 0;
  start = Clock::now();
  for (const size_t index : docIndices) {
    const auto stored = shard->getDocument(corpus[index].id);
    if (stored.has_value()) {
      ++foundDocs;
      checksum += stored->fields.size();
    }
  }
  const double docQuerySeconds = secondsSince(start);
  std::cout << "query get_document ops=" << docIndices.size()
            << " found=" << foundDocs
            << " seconds=" << docQuerySeconds
            << " ops_per_sec=" << (static_cast<double>(docIndices.size()) /
                                   docQuerySeconds)
            << " avg_us=" << (docQuerySeconds * 1e6 /
                              static_cast<double>(std::max<size_t>(
                                  1, docIndices.size())))
            << " checksum=" << checksum << "\n";

  std::vector<std::string> lookupTerms;
  lookupTerms.reserve(options.termLookups);
  for (size_t i = 0; i < options.termLookups; ++i) {
    lookupTerms.push_back(vocab[static_cast<size_t>(rng() % vocab.size())]);
  }
  size_t foundTerms = 0;
  start = Clock::now();
  for (const std::string& term : lookupTerms) {
    if (shard->getTermStats("body", term).has_value()) ++foundTerms;
  }
  const double termLookupSeconds = secondsSince(start);
  std::cout << "query get_term_stats ops=" << lookupTerms.size()
            << " found=" << foundTerms
            << " seconds=" << termLookupSeconds
            << " ops_per_sec=" << (static_cast<double>(lookupTerms.size()) /
                                   termLookupSeconds)
            << " avg_us=" << (termLookupSeconds * 1e6 /
                              static_cast<double>(std::max<size_t>(
                                  1, lookupTerms.size())))
            << "\n";

  const std::vector<std::string> queriedTerms = {
      "common", "frequent", "medium", "rare", "t000001", "missingterm"};
  for (const std::string& term : queriedTerms) {
    const auto stats = shard->getTermStats("body", term);
    const size_t docFreq = stats.has_value() ? stats->docFreq : 0;
    const std::vector<Posting> warmup = shard->getPostings("body", term);
    size_t iterations = options.postingsIters;
    if (docFreq > 0) {
      const size_t bounded =
          std::max<size_t>(1, 500000 / docFreq);
      iterations = std::min(iterations, bounded);
    }
    if (iterations == 0) iterations = 1;
    size_t resultChecksum = 0;
    start = Clock::now();
    for (size_t i = 0; i < iterations; ++i) {
      const std::vector<Posting> result = shard->getPostings("body", term);
      resultChecksum += result.size();
    }
    const double querySeconds = secondsSince(start);
    std::cout << "query get_postings term=" << term
              << " df=" << docFreq
              << " result=" << warmup.size()
              << " iters=" << iterations
              << " seconds=" << querySeconds
              << " ms_per_op=" << (querySeconds * 1000.0 /
                                   static_cast<double>(iterations))
              << " ns_per_posting="
              << (docFreq == 0
                      ? 0.0
                      : querySeconds * 1e9 /
                            (static_cast<double>(iterations) *
                             static_cast<double>(docFreq)))
              << " checksum=" << resultChecksum << "\n";
  }

  const std::vector<std::string> prefixes = {
      "", "t00", "t000", "t000001", "zzz"};
  for (const std::string& prefix : prefixes) {
    size_t count = 0;
    start = Clock::now();
    for (size_t i = 0; i < options.listIters; ++i) {
      const std::vector<TermInfo> terms = shard->listTerms("body", prefix);
      count = terms.size();
    }
    const double listSeconds = secondsSince(start);
    std::cout << "query list_terms prefix='" << prefix << "'"
              << " result=" << count
              << " iters=" << options.listIters
              << " seconds=" << listSeconds
              << " ms_per_op=" << (listSeconds * 1000.0 /
                                   static_cast<double>(options.listIters))
              << "\n";
  }

  printStorageSize(workdir, "storage after_index");

  if (!updateDocs.empty()) {
    start = Clock::now();
    if (options.updateMode == "seq") {
      for (const BenchDoc& doc : updateDocs) {
        shard->upsertDocument(doc.id, doc.document, doc.postings);
      }
    } else {
      Shard::WriteBatch batch(*shard);
      for (size_t startIndex = 0; startIndex < updateDocs.size();
           startIndex += options.batchSize) {
        const size_t endIndex =
            std::min(updateDocs.size(), startIndex + options.batchSize);
        for (size_t i = startIndex; i < endIndex; ++i) {
          batch.upsertDocument(updateDocs[i].id, updateDocs[i].document,
                               updateDocs[i].postings);
        }
        batch.commit();
      }
    }
    const double updateSeconds = secondsSince(start);
    std::cout << "update docs=" << updateDocs.size()
              << " seconds=" << updateSeconds
              << " ops_per_sec=" << (static_cast<double>(updateDocs.size()) /
                                     updateSeconds)
              << " shard_docs=" << shard->documentCount() << "\n";
  }
  if (!deleteIds.empty()) {
    const size_t beforeDelete = shard->documentCount();
    start = Clock::now();
    if (options.mode == "seq") {
      for (const std::string& id : deleteIds) {
        shard->removeDocument(id);
      }
    } else {
      Shard::WriteBatch batch(*shard);
      for (size_t startIndex = 0; startIndex < deleteIds.size();
           startIndex += options.batchSize) {
        const size_t endIndex =
            std::min(deleteIds.size(), startIndex + options.batchSize);
        for (size_t i = startIndex; i < endIndex; ++i) {
          batch.removeDocument(deleteIds[i]);
        }
        batch.commit();
      }
    }
    const double deleteSeconds = secondsSince(start);
    const size_t removed = beforeDelete - shard->documentCount();
    std::cout << "delete ids=" << deleteIds.size()
              << " removed=" << removed
              << " seconds=" << deleteSeconds
              << " ops_per_sec=" << (static_cast<double>(deleteIds.size()) /
                                     deleteSeconds)
              << " shard_docs=" << shard->documentCount() << "\n";
  }

  printStorageSize(workdir, "storage after_changes");

  const std::filesystem::path compactDir(options.workdir + "-compact");
  if (options.compact) {
    std::filesystem::remove_all(compactDir, error);
    start = Clock::now();
    shard->compactTo(compactDir.string());
    const double compactSeconds = secondsSince(start);
    std::cout << "compact seconds=" << compactSeconds << "\n";
    printStorageSize(compactDir, "storage compacted");
  }

  shard.reset();
  start = Clock::now();
  auto reopened = std::make_unique<Shard>(options.workdir, makeSchema(),
                                          makeShardOptions(options));
  const double reopenSeconds = secondsSince(start);
  std::cout << "reopen ms=" << (reopenSeconds * 1000.0)
            << " shard_docs=" << reopened->documentCount() << "\n";
  reopened.reset();

  if (!options.keep) {
    std::filesystem::remove_all(workdir, error);
    std::filesystem::remove_all(compactDir, error);
  }
  return 0;
}
