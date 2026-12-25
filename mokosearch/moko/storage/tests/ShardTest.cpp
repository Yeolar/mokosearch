#include "moko/storage/Shard.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <lmdb.h>
#include <map>
#include <optional>
#include <random>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include <gtest/gtest.h>
#include <unistd.h>

#include "moko/record/DataType.h"
#include "moko/record/RecordMeta.h"
#include "moko/record/Value.h"

namespace moko {
namespace {

RecordMeta makeSchema() {
  RecordMeta meta;
  meta.addField("id", DataType::String);
  meta.addField("title", DataType::String);
  meta.addField("body", DataType::String);
  meta.addField("views", DataType::Int64);
  meta.addField("published", DataType::Bool);
  meta.addField("tags", DataType::String, 0, 0);
  return meta;
}

Value makeDocument(const std::string& id,
                   const std::string& title,
                   const std::string& body,
                   int64_t views,
                   bool published,
                   Value tags) {
  return Value::object({{"id", id},
                        {"title", title},
                        {"body", body},
                        {"views", views},
                        {"published", published},
                        {"tags", std::move(tags)}});
}

TermPostings termPostings(std::string term,
                          uint32_t frequency,
                          std::vector<uint32_t> positions) {
  TermPostings postings;
  postings.term = std::move(term);
  postings.frequency = frequency;
  postings.positions = std::move(positions);
  return postings;
}

FieldPostings fieldPostings(std::string field,
                            std::vector<TermPostings> terms) {
  FieldPostings postings;
  postings.field = std::move(field);
  postings.terms = std::move(terms);
  return postings;
}

struct RandomDoc {
  Value value;
  std::map<std::string, std::vector<uint32_t>> positions;
};

RandomDoc makeRandomDoc(const std::string& id, std::mt19937_64& rng) {
  std::vector<std::string> tokens;
  tokens.push_back("common");
  for (int i = 0; i < 8; ++i) {
    if (rng() % 3 == 0) tokens.push_back("t" + std::to_string(i));
  }
  RandomDoc doc;
  for (size_t i = 0; i < tokens.size(); ++i) {
    doc.positions[tokens[i]].push_back(static_cast<uint32_t>(i));
  }
  doc.value = makeDocument(id, "title", "body",
                           static_cast<int64_t>(rng() % 1000),
                           (rng() % 2) == 0, Value::array({}));
  return doc;
}

FieldPostings titlePostings(
    const std::map<std::string, std::vector<uint32_t>>& positions) {
  FieldPostings field;
  field.field = "title";
  for (const auto& item : positions) {
    TermPostings term;
    term.term = item.first;
    term.frequency = static_cast<uint32_t>(item.second.size());
    term.positions = item.second;
    field.terms.push_back(std::move(term));
  }
  return field;
}

class ShardTest : public ::testing::Test {
 protected:
  void SetUp() override {
    const auto* info = ::testing::UnitTest::GetInstance()->current_test_info();
    path_ = std::filesystem::temp_directory_path() /
            ("moko-shard-test-" + std::to_string(::getpid()) + "-" +
             info->name());
    compactPath_ = std::filesystem::path(path_.string() + "-compact");
    std::error_code error;
    std::filesystem::remove_all(path_, error);
    std::filesystem::remove_all(compactPath_, error);
  }

  void TearDown() override {
    std::error_code error;
    std::filesystem::remove_all(path_, error);
    std::filesystem::remove_all(compactPath_, error);
  }

  std::filesystem::path path_;
  std::filesystem::path compactPath_;
};

TEST_F(ShardTest, OrdinalLookupAndListing) {
  {
    Shard empty(path_.string(), makeSchema());
    EXPECT_TRUE(empty.listDocumentOrdinals().empty());
    EXPECT_FALSE(empty.getDocumentByOrdinal(0).has_value());
  }
  std::filesystem::remove_all(path_);

  {
    Shard shard(path_.string(), makeSchema());
    shard.upsertDocument(
        "doc-b", makeDocument("doc-b", "second", "body b", 2, false,
                              Value::array({})));
    shard.upsertDocument(
        "doc-a", makeDocument("doc-a", "first", "body a", 1, true,
                              Value::array({"tag"})));

    std::vector<uint64_t> ordinals = shard.listDocumentOrdinals();
    ASSERT_EQ(ordinals.size(), 2u);
    EXPECT_EQ(ordinals[0], 0u);
    EXPECT_EQ(ordinals[1], 1u);

    const auto first = shard.getDocumentByOrdinal(0);
    ASSERT_TRUE(first.has_value());
    EXPECT_EQ(first->find("id")->asString(), "doc-b");
    EXPECT_EQ(first->find("title")->asString(), "second");
    const auto second = shard.getDocumentByOrdinal(1);
    ASSERT_TRUE(second.has_value());
    EXPECT_EQ(second->find("id")->asString(), "doc-a");
    EXPECT_FALSE(shard.getDocumentByOrdinal(2).has_value());

    // Updating a document preserves its ordinal and replaces the record.
    shard.upsertDocument(
        "doc-b", makeDocument("doc-b", "updated", "body b2", 9, true,
                              Value::array({"new"})));
    ordinals = shard.listDocumentOrdinals();
    ASSERT_EQ(ordinals.size(), 2u);
    EXPECT_EQ(ordinals[0], 0u);
    const auto updated = shard.getDocumentByOrdinal(0);
    ASSERT_TRUE(updated.has_value());
    EXPECT_EQ(updated->find("title")->asString(), "updated");
    EXPECT_EQ(updated->find("views")->asInt(), 9);

    // Removing an ordinal leaves a gap; later documents do not reuse it.
    EXPECT_TRUE(shard.removeDocument("doc-a"));
    ordinals = shard.listDocumentOrdinals();
    ASSERT_EQ(ordinals.size(), 1u);
    EXPECT_EQ(ordinals[0], 0u);
    EXPECT_FALSE(shard.getDocumentByOrdinal(1).has_value());
    shard.upsertDocument(
        "doc-c", makeDocument("doc-c", "third", "body c", 3, false,
                              Value::array({})));
    ordinals = shard.listDocumentOrdinals();
    ASSERT_EQ(ordinals.size(), 2u);
    EXPECT_EQ(ordinals[0], 0u);
    EXPECT_EQ(ordinals[1], 2u);
  }

  Shard reopened(path_.string(), makeSchema());
  const std::vector<uint64_t> ordinals = reopened.listDocumentOrdinals();
  ASSERT_EQ(ordinals.size(), 2u);
  EXPECT_EQ(ordinals[0], 0u);
  EXPECT_EQ(ordinals[1], 2u);
  ASSERT_TRUE(reopened.getDocumentByOrdinal(2).has_value());
  EXPECT_EQ(reopened.getDocumentByOrdinal(2)->find("id")->asString(), "doc-c");
  EXPECT_FALSE(reopened.getDocumentByOrdinal(1).has_value());
}

TEST_F(ShardTest, ForwardAndInvertedBasics) {
  Shard shard(path_.string(), makeSchema());
  EXPECT_EQ(shard.documentCount(), 0u);
  EXPECT_FALSE(shard.getDocument("missing").has_value());
  EXPECT_GT(shard.maxKeySize(), 0u);
  EXPECT_EQ(shard.path(), path_.string());
  EXPECT_EQ(shard.schema().size(), 6u);

  const Value doc1 = makeDocument("doc-1", "hello hello world", "hello search",
                                  7, true, Value::array({"a", "b"}));
  const Value doc2 = makeDocument("doc-2", "hello there", "unrelated", 11,
                                  false, Value::array({}));
  shard.upsertDocument(
      "doc-1", doc1,
      {fieldPostings("title",
                     {termPostings("hello", 2, {0, 1}),
                      termPostings("world", 1, {2})}),
       fieldPostings("body", {termPostings("hello", 1, {0}),
                              termPostings("search", 1, {1})})});
  shard.upsertDocument(
      "doc-2", doc2,
      {fieldPostings("title", {termPostings("hello", 1, {0}),
                               termPostings("there", 1, {1})})});

  EXPECT_EQ(shard.documentCount(), 2u);
  const auto stored1 = shard.getDocument("doc-1");
  ASSERT_TRUE(stored1.has_value());
  EXPECT_EQ(stored1->docId, 0u);
  EXPECT_EQ(stored1->id, "doc-1");
  EXPECT_TRUE(stored1->fields == doc1);

  const auto stored2 = shard.getDocument("doc-2");
  ASSERT_TRUE(stored2.has_value());
  EXPECT_EQ(stored2->docId, 1u);
  EXPECT_TRUE(stored2->fields == doc2);

  const auto hello = shard.getPostings("title", "hello");
  ASSERT_EQ(hello.size(), 2u);
  EXPECT_EQ(hello[0].docId, 0u);
  EXPECT_EQ(hello[0].frequency, 2u);
  EXPECT_EQ(hello[0].positions, (std::vector<uint32_t>{0, 1}));
  EXPECT_EQ(hello[1].docId, 1u);
  EXPECT_EQ(hello[1].frequency, 1u);
  EXPECT_EQ(hello[1].positions, (std::vector<uint32_t>{0}));
  EXPECT_TRUE(shard.getPostings("title", "absent").empty());

  const auto helloStats = shard.getTermStats("title", "hello");
  ASSERT_TRUE(helloStats.has_value());
  EXPECT_EQ(helloStats->docFreq, 2u);
  EXPECT_EQ(helloStats->totalFreq, 3u);
  const auto worldStats = shard.getTermStats("title", "world");
  ASSERT_TRUE(worldStats.has_value());
  EXPECT_EQ(worldStats->docFreq, 1u);
  EXPECT_EQ(worldStats->totalFreq, 1u);
  EXPECT_FALSE(shard.getTermStats("title", "absent").has_value());

  // The same term in two fields has independent postings and statistics.
  const auto bodyHello = shard.getPostings("body", "hello");
  ASSERT_EQ(bodyHello.size(), 1u);
  EXPECT_EQ(bodyHello[0].docId, 0u);
  const auto bodyStats = shard.getTermStats("body", "hello");
  ASSERT_TRUE(bodyStats.has_value());
  EXPECT_EQ(bodyStats->docFreq, 1u);

  const auto titleTerms = shard.listTerms("title");
  ASSERT_EQ(titleTerms.size(), 3u);
  EXPECT_EQ(titleTerms[0].term, "hello");
  EXPECT_EQ(titleTerms[1].term, "there");
  EXPECT_EQ(titleTerms[2].term, "world");
  EXPECT_EQ(titleTerms[0].stats.docFreq, 2u);
  EXPECT_EQ(titleTerms[0].stats.totalFreq, 3u);

  const auto titleTermsH = shard.listTerms("title", "h");
  ASSERT_EQ(titleTermsH.size(), 1u);
  EXPECT_EQ(titleTermsH[0].term, "hello");
  EXPECT_TRUE(shard.listTerms("title", "the").size() == 1u);
  EXPECT_TRUE(shard.listTerms("title", "zzz").empty());
  EXPECT_TRUE(shard.listTerms("tags").empty());

  EXPECT_THROW(shard.getPostings("unknown", "x"), std::invalid_argument);
  EXPECT_THROW(shard.getTermStats("unknown", "x"), std::invalid_argument);
  EXPECT_THROW(shard.listTerms("unknown"), std::invalid_argument);
}

TEST_F(ShardTest, GetDocumentResultOwnsDecodedFields) {
  std::optional<StoredDocument> stored;
  {
    Shard shard(path_.string(), makeSchema());
    shard.upsertDocument(
        "doc-1",
        makeDocument("doc-1", "title text", "body text", 7, true,
                     Value::array({"tag-a"})),
        {fieldPostings("title", {termPostings("hello", 1, {0})})});
    stored = shard.getDocument("doc-1");
    ASSERT_TRUE(stored.has_value());
    EXPECT_TRUE(shard.removeDocument("doc-1"));
  }
  ASSERT_TRUE(stored.has_value());
  EXPECT_EQ(stored->id, "doc-1");
  EXPECT_EQ(stored->fields["title"], Value("title text"));
  EXPECT_EQ(stored->fields["tags"], Value::array({"tag-a"}));
}

TEST_F(ShardTest, UpsertReplacesPostingsAndKeepsOrdinal) {
  Shard shard(path_.string(), makeSchema());
  const Value first = makeDocument("doc-1", "hello hello world", "old text",
                                   1, true, Value::array({"a"}));
  shard.upsertDocument(
      "doc-1", first,
      {fieldPostings("title", {termPostings("hello", 2, {0, 1}),
                               termPostings("world", 1, {2})}),
       fieldPostings("body", {termPostings("old", 1, {0}),
                              termPostings("text", 1, {1})})});
  ASSERT_TRUE(shard.getTermStats("title", "hello").has_value());

  const Value second = makeDocument("doc-1", "hello again", "new text", 2,
                                    false, Value::array({}));
  shard.upsertDocument(
      "doc-1", second,
      {fieldPostings("title", {termPostings("hello", 1, {0}),
                               termPostings("again", 1, {1})}),
       fieldPostings("body", {termPostings("new", 1, {0}),
                              termPostings("text", 1, {1})})});

  EXPECT_EQ(shard.documentCount(), 1u);
  const auto stored = shard.getDocument("doc-1");
  ASSERT_TRUE(stored.has_value());
  EXPECT_EQ(stored->docId, 0u);
  EXPECT_TRUE(stored->fields == second);

  const auto hello = shard.getPostings("title", "hello");
  ASSERT_EQ(hello.size(), 1u);
  EXPECT_EQ(hello[0].docId, 0u);
  EXPECT_EQ(hello[0].frequency, 1u);
  EXPECT_EQ(hello[0].positions, (std::vector<uint32_t>{0}));
  const auto helloStats = shard.getTermStats("title", "hello");
  ASSERT_TRUE(helloStats.has_value());
  EXPECT_EQ(helloStats->docFreq, 1u);
  EXPECT_EQ(helloStats->totalFreq, 1u);

  EXPECT_TRUE(shard.getPostings("title", "world").empty());
  EXPECT_FALSE(shard.getTermStats("title", "world").has_value());
  EXPECT_TRUE(shard.getPostings("body", "old").empty());
  EXPECT_TRUE(shard.getPostings("body", "new").size() == 1u);
  EXPECT_TRUE(shard.getTermStats("title", "again").has_value());

  // Updating doc-1 must not touch doc-2 or allocate a new ordinal.
  const Value other =
      makeDocument("doc-2", "hello", "body", 0, false, Value::array({}));
  shard.upsertDocument("doc-2", other,
                       {fieldPostings("title", {termPostings("hello", 1, {0})})});
  shard.upsertDocument("doc-1", second,
                       {fieldPostings("title", {termPostings("hello", 1, {0})})});
  EXPECT_EQ(shard.documentCount(), 2u);
  const auto storedOther = shard.getDocument("doc-2");
  ASSERT_TRUE(storedOther.has_value());
  EXPECT_EQ(storedOther->docId, 1u);
  EXPECT_TRUE(shard.getTermStats("title", "again") == std::nullopt);
}

TEST_F(ShardTest, RemoveDeletesForwardAndInvertedData) {
  Shard shard(path_.string(), makeSchema());
  const Value doc1 = makeDocument("doc-1", "hello", "shared", 1, true,
                                  Value::array({"a"}));
  const Value doc2 = makeDocument("doc-2", "hello", "shared", 2, false,
                                  Value::array({}));
  shard.upsertDocument(
      "doc-1", doc1,
      {fieldPostings("title", {termPostings("hello", 1, {0}),
                               termPostings("only1", 1, {1})}),
       fieldPostings("body", {termPostings("shared", 1, {0})})});
  shard.upsertDocument(
      "doc-2", doc2,
      {fieldPostings("title", {termPostings("hello", 1, {0})}),
       fieldPostings("body", {termPostings("shared", 1, {0})})});

  EXPECT_TRUE(shard.removeDocument("doc-1"));
  EXPECT_FALSE(shard.removeDocument("doc-1"));
  EXPECT_EQ(shard.documentCount(), 1u);
  EXPECT_FALSE(shard.getDocument("doc-1").has_value());

  const auto titleHello = shard.getPostings("title", "hello");
  ASSERT_EQ(titleHello.size(), 1u);
  EXPECT_EQ(titleHello[0].docId, 1u);
  EXPECT_FALSE(shard.getTermStats("title", "only1").has_value());
  EXPECT_TRUE(shard.getPostings("title", "only1").empty());
  const auto sharedStats = shard.getTermStats("body", "shared");
  ASSERT_TRUE(sharedStats.has_value());
  EXPECT_EQ(sharedStats->docFreq, 1u);
  EXPECT_EQ(sharedStats->totalFreq, 1u);

  // Removed ordinals are not reused.
  shard.upsertDocument(
      "doc-1", doc1,
      {fieldPostings("title", {termPostings("hello", 1, {0})})});
  EXPECT_EQ(shard.documentCount(), 2u);
  const auto revived = shard.getDocument("doc-1");
  ASSERT_TRUE(revived.has_value());
  EXPECT_EQ(revived->docId, 2u);
  const auto revivedHello = shard.getPostings("title", "hello");
  ASSERT_EQ(revivedHello.size(), 2u);
  EXPECT_EQ(revivedHello[0].docId, 1u);
  EXPECT_EQ(revivedHello[1].docId, 2u);

  EXPECT_TRUE(shard.removeDocument("doc-2"));
  EXPECT_TRUE(shard.removeDocument("doc-1"));
  EXPECT_EQ(shard.documentCount(), 0u);
  EXPECT_TRUE(shard.getPostings("title", "hello").empty());
  EXPECT_TRUE(shard.listTerms("title").empty());
  EXPECT_TRUE(shard.listTerms("body").empty());
  EXPECT_FALSE(shard.removeDocument("missing"));
}

TEST_F(ShardTest, PersistsAcrossReopen) {
  const Value doc1 = makeDocument("doc-1", "persisted", "first", 1, true,
                                  Value::array({"a"}));
  const Value doc2 = makeDocument("doc-2", "persisted", "second", 2, false,
                                  Value::array({}));
  {
    Shard shard(path_.string(), makeSchema());
    shard.upsertDocument(
        "doc-1", doc1,
        {fieldPostings("title", {termPostings("persisted", 1, {0}),
                                 termPostings("alpha", 1, {1})})});
    shard.upsertDocument(
        "doc-2", doc2,
        {fieldPostings("title", {termPostings("persisted", 1, {0})})});
  }
  {
    Shard shard(path_.string(), makeSchema());
    EXPECT_EQ(shard.documentCount(), 2u);
    const auto stored1 = shard.getDocument("doc-1");
    ASSERT_TRUE(stored1.has_value());
    EXPECT_TRUE(stored1->fields == doc1);
    const auto persisted = shard.getPostings("title", "persisted");
    ASSERT_EQ(persisted.size(), 2u);
    EXPECT_EQ(persisted[0].docId, 0u);
    EXPECT_EQ(persisted[1].docId, 1u);
    const auto stats = shard.getTermStats("title", "persisted");
    ASSERT_TRUE(stats.has_value());
    EXPECT_EQ(stats->docFreq, 2u);
    EXPECT_EQ(stats->totalFreq, 2u);
    const auto terms = shard.listTerms("title");
    ASSERT_EQ(terms.size(), 2u);
    EXPECT_EQ(terms[0].term, "alpha");
    EXPECT_EQ(terms[1].term, "persisted");

    shard.upsertDocument(
        "doc-2", doc2,
        {fieldPostings("title", {termPostings("persisted", 1, {0}),
                                 termPostings("beta", 1, {1})})});
    const Value doc3 = makeDocument("doc-3", "gamma", "third", 3, true,
                                    Value::array({}));
    shard.upsertDocument(
        "doc-3", doc3,
        {fieldPostings("title", {termPostings("gamma", 1, {0})})});
    const auto stored3 = shard.getDocument("doc-3");
    ASSERT_TRUE(stored3.has_value());
    EXPECT_EQ(stored3->docId, 2u);
    EXPECT_EQ(shard.documentCount(), 3u);
    EXPECT_TRUE(shard.removeDocument("doc-1"));
    EXPECT_EQ(shard.documentCount(), 2u);
  }
  {
    Shard shard(path_.string(), makeSchema());
    EXPECT_EQ(shard.documentCount(), 2u);
    EXPECT_FALSE(shard.getDocument("doc-1").has_value());
    EXPECT_FALSE(shard.getTermStats("title", "alpha").has_value());
    EXPECT_TRUE(shard.getTermStats("title", "beta").has_value());
    EXPECT_TRUE(shard.getTermStats("title", "gamma").has_value());
    EXPECT_EQ(shard.getPostings("title", "persisted").size(), 1u);
  }
  {
    RecordMeta changed = makeSchema();
    changed.addField("extra", DataType::Int32);
    EXPECT_THROW(
        {
          Shard shard(path_.string(), changed);
        },
        std::runtime_error);
  }
  {
    Shard shard(path_.string(), makeSchema());
    EXPECT_EQ(shard.documentCount(), 2u);
    EXPECT_TRUE(shard.getDocument("doc-2").has_value());
    EXPECT_TRUE(shard.getDocument("doc-3").has_value());
  }
}

TEST_F(ShardTest, RejectsUnrelatedLmdbEnvironment) {
  std::filesystem::create_directories(path_);
  MDB_env* env = nullptr;
  ASSERT_EQ(0, mdb_env_create(&env));
  ASSERT_EQ(0, mdb_env_set_mapsize(env, size_t{1} << 20));
  ASSERT_EQ(0, mdb_env_open(env, path_.string().c_str(), 0, 0664));
  MDB_txn* txn = nullptr;
  ASSERT_EQ(0, mdb_txn_begin(env, nullptr, 0, &txn));
  MDB_dbi dbi = 0;
  ASSERT_EQ(0, mdb_dbi_open(txn, nullptr, 0, &dbi));
  char key[] = "foreign";
  char value[] = "data";
  MDB_val keyValue{sizeof(key) - 1, key};
  MDB_val dataValue{sizeof(value) - 1, value};
  ASSERT_EQ(0, mdb_put(txn, dbi, &keyValue, &dataValue, 0));
  ASSERT_EQ(0, mdb_txn_commit(txn));
  mdb_env_close(env);

  EXPECT_THROW(
      {
        Shard shard(path_.string(), makeSchema());
      },
      std::runtime_error);
}

TEST_F(ShardTest, MapFullRollsBackInFlightUpdate) {
  ShardOptions options;
  options.mapSizeBytes = size_t{1} << 20;
  Shard shard(path_.string(), makeSchema(), options);
  const Value original = makeDocument("doc-1", "hello", "body", 1, true,
                                      Value::array({}));
  shard.upsertDocument(
      "doc-1", original,
      {fieldPostings("title", {termPostings("hello", 1, {0})})});

  const std::string huge(4 * 1024 * 1024, 'x');
  const Value tooBig =
      makeDocument("doc-1", huge, huge, 2, false, Value::array({}));
  bool failed = false;
  std::string message;
  try {
    shard.upsertDocument(
        "doc-1", tooBig,
        {fieldPostings("title", {termPostings("hello", 2, {0, 1})})});
  } catch (const std::runtime_error& error) {
    failed = true;
    message = error.what();
  }
  EXPECT_TRUE(failed);
  EXPECT_NE(message.find("mapSizeBytes"), std::string::npos) << message;

  EXPECT_EQ(shard.documentCount(), 1u);
  const auto stored = shard.getDocument("doc-1");
  ASSERT_TRUE(stored.has_value());
  EXPECT_TRUE(stored->fields == original);
  const auto postings = shard.getPostings("title", "hello");
  ASSERT_EQ(postings.size(), 1u);
  EXPECT_EQ(postings[0].frequency, 1u);
  EXPECT_EQ(postings[0].positions, (std::vector<uint32_t>{0}));
  const auto stats = shard.getTermStats("title", "hello");
  ASSERT_TRUE(stats.has_value());
  EXPECT_EQ(stats->docFreq, 1u);
  EXPECT_EQ(stats->totalFreq, 1u);
}

TEST_F(ShardTest, ReopenDoesNotShrinkMapSize) {
  const RecordMeta schema = makeSchema();
  {
    ShardOptions options;
    options.mapSizeBytes = size_t{2} << 20;
    Shard shard(path_.string(), schema, options);
    shard.upsertDocument("doc-1", makeDocument("doc-1", "small", "body", 1,
                                               true, Value::array({})));
  }
  {
    ShardOptions options;
    options.mapSizeBytes = size_t{1} << 20;
    Shard shard(path_.string(), schema, options);
    const std::string big(1500 * 1024, 'x');
    const Value document = makeDocument("doc-2", big, "body", 2, true,
                                        Value::array({}));
    EXPECT_NO_THROW(shard.upsertDocument("doc-2", document));
    EXPECT_EQ(shard.documentCount(), 2u);
    EXPECT_TRUE(shard.getDocument("doc-2").has_value());
  }
}

TEST_F(ShardTest, NormalizesInputAndRejectsInvalidDocuments) {
  Shard shard(path_.string(), makeSchema());
  const Value document = makeDocument("doc-1", "dup dup derived", "body", 5,
                                      true, Value::array({"a"}));
  shard.upsertDocument(
      "doc-1", document,
      {fieldPostings("title", {termPostings("dup", 1, {2}),
                               termPostings("dup", 2, {0, 1})}),
       fieldPostings("title",
                     {termPostings("derived", 0, {5, 3})}),
       fieldPostings("body", {termPostings("body", 1, {0})})});

  const auto dup = shard.getPostings("title", "dup");
  ASSERT_EQ(dup.size(), 1u);
  EXPECT_EQ(dup[0].frequency, 3u);
  EXPECT_EQ(dup[0].positions, (std::vector<uint32_t>{0, 1, 2}));
  const auto dupStats = shard.getTermStats("title", "dup");
  ASSERT_TRUE(dupStats.has_value());
  EXPECT_EQ(dupStats->docFreq, 1u);
  EXPECT_EQ(dupStats->totalFreq, 3u);

  const auto derived = shard.getPostings("title", "derived");
  ASSERT_EQ(derived.size(), 1u);
  EXPECT_EQ(derived[0].frequency, 2u);
  EXPECT_EQ(derived[0].positions, (std::vector<uint32_t>{3, 5}));

  EXPECT_THROW(
      shard.upsertDocument(
          "doc-2", document,
          {fieldPostings("title", {termPostings("zero", 0, {})})}),
      std::invalid_argument);
  EXPECT_THROW(
      shard.upsertDocument(
          "doc-2", document,
          {fieldPostings("missing", {termPostings("x", 1, {0})})}),
      std::invalid_argument);
  EXPECT_THROW(shard.upsertDocument("doc-2", Value::array()),
               std::invalid_argument);
  EXPECT_THROW(shard.upsertDocument(
                   "doc-2", Value::object({{"unknown", "x"}})),
               std::invalid_argument);
  EXPECT_THROW(shard.upsertDocument(
                   "doc-2", Value::object({{"title", 1}})),
               std::invalid_argument);
  EXPECT_THROW(shard.upsertDocument("", document), std::invalid_argument);

  const std::string longId(shard.maxKeySize() + 1, 'x');
  EXPECT_THROW(shard.upsertDocument(longId, document),
               std::invalid_argument);
  const std::string longTerm(shard.maxKeySize(), 't');
  EXPECT_THROW(
      shard.upsertDocument(
          "doc-2", document,
          {fieldPostings("title", {termPostings(longTerm, 1, {0})})}),
      std::invalid_argument);

  EXPECT_EQ(shard.documentCount(), 1u);
  EXPECT_FALSE(shard.getDocument("doc-2").has_value());
  EXPECT_THROW(shard.getDocument(longId), std::invalid_argument);
}

TEST_F(ShardTest, HandlesBinaryIdsEmptyTermAndFrequencyOnlyPostings) {
  Shard shard(path_.string(), makeSchema());
  const std::string id("bin\0id", 6);
  const Value document = makeDocument(id, "title", "body", 1, true,
                                      Value::array({}));
  shard.upsertDocument(
      id, document,
      {fieldPostings("title", {termPostings("", 4, {})})});

  const auto stored = shard.getDocument(id);
  ASSERT_TRUE(stored.has_value());
  EXPECT_EQ(stored->id, id);
  EXPECT_TRUE(stored->fields == document);

  const auto postings = shard.getPostings("title", "");
  ASSERT_EQ(postings.size(), 1u);
  EXPECT_EQ(postings[0].frequency, 4u);
  EXPECT_TRUE(postings[0].positions.empty());
  const auto stats = shard.getTermStats("title", "");
  ASSERT_TRUE(stats.has_value());
  EXPECT_EQ(stats->docFreq, 1u);
  EXPECT_EQ(stats->totalFreq, 4u);
  const auto terms = shard.listTerms("title");
  ASSERT_EQ(terms.size(), 1u);
  EXPECT_EQ(terms[0].term, "");

  EXPECT_TRUE(shard.removeDocument(id));
  EXPECT_EQ(shard.documentCount(), 0u);
  EXPECT_FALSE(shard.getDocument(id).has_value());
  EXPECT_TRUE(shard.listTerms("title").empty());
}

TEST_F(ShardTest, PreservesEmptyAndMissingFields) {
  Shard shard(path_.string(), makeSchema());
  const Value emptyFields =
      makeDocument("doc-1", "", "body", 0, false, Value::array({}));
  shard.upsertDocument("doc-1", emptyFields);
  const auto stored = shard.getDocument("doc-1");
  ASSERT_TRUE(stored.has_value());
  EXPECT_TRUE(stored->fields == emptyFields);
  EXPECT_TRUE(stored->fields["title"].isString());
  EXPECT_TRUE(stored->fields["title"].asString().empty());
  EXPECT_TRUE(stored->fields["tags"].isArray());
  EXPECT_TRUE(stored->fields["tags"].asArray().empty());
  EXPECT_EQ(stored->fields["views"], Value(0));
  EXPECT_EQ(stored->fields["published"], Value(false));
  EXPECT_TRUE(shard.removeDocument("doc-1"));
  EXPECT_EQ(shard.documentCount(), 0u);
  EXPECT_FALSE(shard.getDocument("doc-1").has_value());

  const Value partial = Value::object({{"title", "only title"}});
  shard.upsertDocument("doc-2", partial,
                       {fieldPostings("title",
                                      {termPostings("only", 1, {0})})});
  const auto storedPartial = shard.getDocument("doc-2");
  ASSERT_TRUE(storedPartial.has_value());
  EXPECT_TRUE(storedPartial->fields["id"].isNull());
  EXPECT_TRUE(storedPartial->fields["body"].isNull());
  EXPECT_TRUE(storedPartial->fields["tags"].isNull());
  EXPECT_EQ(storedPartial->fields["title"], Value("only title"));
}

TEST_F(ShardTest, EscapedTermsStayOrderedAndAddressable) {
  Shard shard(path_.string(), makeSchema());
  const Value document = makeDocument("doc-1", "terms", "body", 1, true,
                                      Value::array({}));
  const std::string shortTerm = "a";
  const std::string nul = std::string("a\0b", 3);
  const std::string one = std::string("a\x01", 2);
  const std::string longer = "ab";
  shard.upsertDocument(
      "doc-1", document,
      {fieldPostings("title", {termPostings(shortTerm, 1, {0}),
                               termPostings(nul, 1, {1}),
                               termPostings(one, 1, {2}),
                               termPostings(longer, 1, {3})})});

  const auto terms = shard.listTerms("title");
  ASSERT_EQ(terms.size(), 4u);
  EXPECT_EQ(terms[0].term, shortTerm);
  EXPECT_EQ(terms[1].term, nul);
  EXPECT_EQ(terms[2].term, one);
  EXPECT_EQ(terms[3].term, longer);

  const auto nulPostings = shard.getPostings("title", nul);
  ASSERT_EQ(nulPostings.size(), 1u);
  EXPECT_EQ(nulPostings[0].positions, (std::vector<uint32_t>{1}));

  const auto prefixed = shard.listTerms("title", std::string_view("a\0", 2));
  ASSERT_EQ(prefixed.size(), 1u);
  EXPECT_EQ(prefixed[0].term, nul);
  EXPECT_TRUE(shard.getTermStats("title", one).has_value());
}

TEST_F(ShardTest, ManyPostingsIterateInDocOrder) {
  Shard shard(path_.string(), makeSchema());
  constexpr int kCount = 48;
  for (int i = 0; i < kCount; ++i) {
    const std::string id = "doc-" + std::to_string(i);
    const Value document = makeDocument(id, "common", "body", i, i % 2 == 0,
                                        Value::array({}));
    shard.upsertDocument(
        id, document,
        {fieldPostings("title",
                       {termPostings("common", 1, {0}),
                        termPostings("tag" + std::to_string(i), 1, {1})})});
  }
  const auto postings = shard.getPostings("title", "common");
  ASSERT_EQ(postings.size(), static_cast<size_t>(kCount));
  for (int i = 0; i < kCount; ++i) {
    EXPECT_EQ(postings[static_cast<size_t>(i)].docId,
              static_cast<uint64_t>(i));
  }
  const auto stats = shard.getTermStats("title", "common");
  ASSERT_TRUE(stats.has_value());
  EXPECT_EQ(stats->docFreq, static_cast<uint64_t>(kCount));
  EXPECT_EQ(stats->totalFreq, static_cast<uint64_t>(kCount));

  const auto prefixed = shard.listTerms("title", "tag1");
  EXPECT_EQ(prefixed.size(), 11u);  // tag1, tag10..tag19
  for (int i = 0; i < kCount; i += 2) {
    EXPECT_TRUE(shard.removeDocument("doc-" + std::to_string(i)));
  }
  EXPECT_EQ(shard.documentCount(), static_cast<size_t>(kCount / 2));
  const auto remaining = shard.getPostings("title", "common");
  ASSERT_EQ(remaining.size(), static_cast<size_t>(kCount / 2));
  for (int i = 0; i < kCount / 2; ++i) {
    EXPECT_EQ(remaining[static_cast<size_t>(i)].docId,
              static_cast<uint64_t>(i * 2 + 1));
  }
}

TEST_F(ShardTest, ConcurrentSnapshotsDuringUpdates) {
  Shard shard(path_.string(), makeSchema());
  const Value initial = makeDocument("doc-1", "hello", "body", 0, true,
                                     Value::array({}));
  shard.upsertDocument(
      "doc-1", initial,
      {fieldPostings("title", {termPostings("hello", 1, {0})})});

  std::atomic<bool> stop{false};
  std::atomic<bool> failed{false};
  std::vector<std::thread> readers;
  for (int i = 0; i < 4; ++i) {
    readers.emplace_back([&] {
      try {
        while (!stop.load()) {
          const auto document = shard.getDocument("doc-1");
          if (!document.has_value()) {
            failed.store(true);
            break;
          }
          const auto postings = shard.getPostings("title", "hello");
          if (postings.empty()) {
            failed.store(true);
            break;
          }
          if (!shard.getTermStats("title", "hello").has_value()) {
            failed.store(true);
            break;
          }
        }
      } catch (...) {
        failed.store(true);
      }
    });
  }

  bool writerOk = true;
  std::string writerError;
  try {
    for (int i = 0; i < 50; ++i) {
      const Value document = makeDocument("doc-1", "hello", "body", i, true,
                                          Value::array({}));
      shard.upsertDocument(
          "doc-1", document,
          {fieldPostings("title", {termPostings("hello", 1, {0})})});
    }
  } catch (const std::exception& error) {
    writerOk = false;
    writerError = error.what();
  }
  stop.store(true);
  for (std::thread& reader : readers) reader.join();

  EXPECT_TRUE(writerOk) << writerError;
  EXPECT_FALSE(failed.load());
  EXPECT_EQ(shard.documentCount(), 1u);
  const auto stored = shard.getDocument("doc-1");
  ASSERT_TRUE(stored.has_value());
  EXPECT_EQ(stored->fields["views"].asInt(), 49);
  const auto postings = shard.getPostings("title", "hello");
  ASSERT_EQ(postings.size(), 1u);
  EXPECT_EQ(postings[0].frequency, 1u);
}

TEST_F(ShardTest, BatchUpsertSplitsBlocksAndMaintainsOrder) {
  Shard shard(path_.string(), makeSchema());
  constexpr size_t kDocs = 300;
  {
    Shard::WriteBatch batch(shard);
    for (size_t i = 0; i < kDocs; ++i) {
      const std::string id = "doc-" + std::to_string(i);
      const Value document =
          makeDocument(id, "title", "body", static_cast<int64_t>(i),
                       (i % 2) == 0, Value::array({}));
      std::vector<TermPostings> terms;
      terms.push_back(termPostings("common", 1, {0}));
      terms.push_back(termPostings("u" + std::to_string(i), 1, {1}));
      if (i >= 200 && i < 250) {
        terms.push_back(termPostings("later", 1, {2}));
      }
      batch.upsertDocument(id, document, {fieldPostings("title", terms)});
    }
    batch.commit();
  }
  EXPECT_EQ(shard.documentCount(), kDocs);

  const auto common = shard.getPostings("title", "common");
  ASSERT_EQ(common.size(), kDocs);
  for (size_t i = 0; i < kDocs; ++i) {
    EXPECT_EQ(common[i].docId, i);
    EXPECT_EQ(common[i].frequency, 1u);
    EXPECT_EQ(common[i].positions, (std::vector<uint32_t>{0}));
  }
  auto stats = shard.getTermStats("title", "common");
  ASSERT_TRUE(stats.has_value());
  EXPECT_EQ(stats->docFreq, kDocs);
  EXPECT_EQ(stats->totalFreq, kDocs);
  const auto later = shard.getPostings("title", "later");
  ASSERT_EQ(later.size(), 50u);
  EXPECT_EQ(later.front().docId, 200u);
  EXPECT_EQ(later.back().docId, 249u);

  // Update an old document so that it is inserted before the first block of a
  // term introduced by newer documents.
  const Value updated = makeDocument("doc-5", "updated", "body2", 55, true,
                                     Value::array({"x"}));
  {
    Shard::WriteBatch batch(shard);
    batch.upsertDocument(
        "doc-5", updated,
        {fieldPostings("title", {termPostings("common", 2, {0, 1}),
                                 termPostings("later", 1, {2})})});
    batch.commit();
  }
  const auto laterAfterUpdate = shard.getPostings("title", "later");
  ASSERT_EQ(laterAfterUpdate.size(), 51u);
  EXPECT_EQ(laterAfterUpdate.front().docId, 5u);
  EXPECT_EQ(laterAfterUpdate[1].docId, 200u);
  const auto laterStats = shard.getTermStats("title", "later");
  ASSERT_TRUE(laterStats.has_value());
  EXPECT_EQ(laterStats->docFreq, 51u);
  EXPECT_EQ(laterStats->totalFreq, 51u);
  const auto commonAfterUpdate = shard.getPostings("title", "common");
  ASSERT_EQ(commonAfterUpdate.size(), kDocs);
  EXPECT_EQ(commonAfterUpdate[5].docId, 5u);
  EXPECT_EQ(commonAfterUpdate[5].frequency, 2u);
  EXPECT_EQ(commonAfterUpdate[5].positions,
            (std::vector<uint32_t>{0, 1}));
  stats = shard.getTermStats("title", "common");
  ASSERT_TRUE(stats.has_value());
  EXPECT_EQ(stats->docFreq, kDocs);
  EXPECT_EQ(stats->totalFreq, kDocs + 1);
  EXPECT_FALSE(shard.getTermStats("title", "u5").has_value());
  EXPECT_TRUE(shard.getDocument("doc-5")->fields == updated);

  EXPECT_TRUE(shard.removeDocument("doc-0"));
  EXPECT_TRUE(shard.removeDocument("doc-129"));
  EXPECT_TRUE(shard.removeDocument("doc-299"));
  EXPECT_EQ(shard.documentCount(), kDocs - 3);
  const auto remaining = shard.getPostings("title", "common");
  ASSERT_EQ(remaining.size(), kDocs - 3);
  std::vector<bool> present(kDocs, false);
  for (size_t i = 0; i < remaining.size(); ++i) {
    if (i > 0) EXPECT_LT(remaining[i - 1].docId, remaining[i].docId);
    present[static_cast<size_t>(remaining[i].docId)] = true;
  }
  EXPECT_FALSE(present[0]);
  EXPECT_TRUE(present[5]);
  EXPECT_FALSE(present[129]);
  EXPECT_FALSE(present[299]);
  stats = shard.getTermStats("title", "common");
  ASSERT_TRUE(stats.has_value());
  EXPECT_EQ(stats->docFreq, kDocs - 3);
  EXPECT_EQ(stats->totalFreq, kDocs - 2);
  EXPECT_FALSE(shard.getTermStats("title", "u0").has_value());
  EXPECT_FALSE(shard.getTermStats("title", "u299").has_value());
  EXPECT_TRUE(shard.getTermStats("title", "u1").has_value());
}

TEST_F(ShardTest, WriteBatchSemantics) {
  Shard shard(path_.string(), makeSchema());
  const Value docA = makeDocument("a", "aaa", "body", 1, true,
                                  Value::array({}));
  const Value docB = makeDocument("b", "bbb", "body", 2, true,
                                  Value::array({}));
  const Value docC = makeDocument("c", "ccc", "body", 3, true,
                                  Value::array({}));
  const Value docD = makeDocument("d", "ddd", "body", 4, true,
                                  Value::array({}));
  const auto postingsFor = [](const std::string& term) {
    return std::vector<FieldPostings>{
        fieldPostings("title", {termPostings(term, 1, {0})})};
  };
  {
    Shard::WriteBatch batch(shard);
    batch.upsertDocument("a", docA, postingsFor("termA"));
    batch.upsertDocument("b", docB, postingsFor("termB"));
    batch.commit();
    EXPECT_EQ(shard.documentCount(), 2u);
    batch.upsertDocument("c", docC, postingsFor("termC"));
    batch.commit();
    EXPECT_EQ(shard.documentCount(), 3u);
  }

  {
    Shard::WriteBatch batch(shard);
    batch.upsertDocument("dup", docA, postingsFor("dupA"));
    EXPECT_THROW(batch.upsertDocument("dup", docB, postingsFor("dupB")),
                 std::invalid_argument);
    batch.commit();
  }
  EXPECT_EQ(shard.documentCount(), 4u);
  const auto duplicate = shard.getDocument("dup");
  ASSERT_TRUE(duplicate.has_value());
  EXPECT_EQ(duplicate->fields["views"], Value(1));
  EXPECT_EQ(shard.getPostings("title", "dupA").size(), 1u);
  EXPECT_TRUE(shard.getPostings("title", "dupB").empty());

  {
    Shard::WriteBatch batch(shard);
    batch.upsertDocument("dropped", docD, postingsFor("dropped"));
  }
  EXPECT_EQ(shard.documentCount(), 4u);
  EXPECT_FALSE(shard.getDocument("dropped").has_value());

  {
    Shard::WriteBatch batch(shard);
    EXPECT_THROW(batch.upsertDocument("bad", Value::object({{"title", 1}})),
                 std::invalid_argument);
    batch.upsertDocument("d", docD, postingsFor("termD"));
    batch.commit();
  }
  EXPECT_EQ(shard.documentCount(), 5u);
  EXPECT_TRUE(shard.getDocument("d").has_value());
  EXPECT_EQ(shard.getPostings("title", "termD").size(), 1u);
}

TEST_F(ShardTest, WriteBatchRemovals) {
  Shard shard(path_.string(), makeSchema());
  {
    Shard::WriteBatch batch(shard);
    for (int i = 1; i <= 4; ++i) {
      const std::string id = "doc-" + std::to_string(i);
      const Value document =
          makeDocument(id, "title", "body", i, true, Value::array({}));
      batch.upsertDocument(
          id, document,
          {fieldPostings("title",
                         {termPostings("common", 1, {0}),
                          termPostings("unique" + std::to_string(i), 1, {1})})});
    }
    batch.commit();
  }
  EXPECT_EQ(shard.documentCount(), 4u);

  {
    Shard::WriteBatch batch(shard);
    batch.removeDocument("doc-1");
    batch.removeDocument("doc-3");
    batch.removeDocument("missing");
    batch.commit();
  }
  EXPECT_EQ(shard.documentCount(), 2u);
  EXPECT_FALSE(shard.getDocument("doc-1").has_value());
  EXPECT_FALSE(shard.getDocument("doc-3").has_value());
  const auto common = shard.getPostings("title", "common");
  ASSERT_EQ(common.size(), 2u);
  EXPECT_EQ(common[0].docId, 1u);
  EXPECT_EQ(common[1].docId, 3u);
  const auto stats = shard.getTermStats("title", "common");
  ASSERT_TRUE(stats.has_value());
  EXPECT_EQ(stats->docFreq, 2u);
  EXPECT_EQ(stats->totalFreq, 2u);
  EXPECT_FALSE(shard.getTermStats("title", "unique1").has_value());
  EXPECT_FALSE(shard.getTermStats("title", "unique3").has_value());
  EXPECT_TRUE(shard.listTerms("title", "unique1").empty());

  {
    Shard::WriteBatch batch(shard);
    batch.removeDocument("doc-2");
    const Value document = makeDocument("doc-5", "title", "body", 5, true,
                                        Value::array({}));
    batch.upsertDocument(
        "doc-5", document,
        {fieldPostings("title", {termPostings("common", 1, {0}),
                                 termPostings("unique5", 1, {1})})});
    batch.commit();
  }
  EXPECT_EQ(shard.documentCount(), 2u);
  EXPECT_FALSE(shard.getDocument("doc-2").has_value());
  const auto commonAfter = shard.getPostings("title", "common");
  ASSERT_EQ(commonAfter.size(), 2u);
  EXPECT_EQ(commonAfter[0].docId, 3u);
  EXPECT_EQ(commonAfter[1].docId, 4u);
  const auto stored5 = shard.getDocument("doc-5");
  ASSERT_TRUE(stored5.has_value());
  EXPECT_EQ(stored5->docId, 4u);

  {
    Shard::WriteBatch batch(shard);
    batch.removeDocument("doc-4");
    EXPECT_THROW(batch.removeDocument("doc-4"), std::invalid_argument);
    batch.commit();
  }
  EXPECT_EQ(shard.documentCount(), 1u);
  EXPECT_FALSE(shard.getDocument("doc-4").has_value());

  {
    Shard::WriteBatch batch(shard);
    batch.removeDocument("doc-5");
  }
  EXPECT_EQ(shard.documentCount(), 1u);
  EXPECT_TRUE(shard.getDocument("doc-5").has_value());
}

TEST_F(ShardTest, BatchCommitRollsBackOnMapFull) {
  ShardOptions options;
  options.mapSizeBytes = size_t{1} << 20;
  Shard shard(path_.string(), makeSchema(), options);
  const Value small = makeDocument("small", "small", "body", 1, true,
                                   Value::array({}));
  const std::string hugeText(4 * 1024 * 1024, 'x');
  const Value huge = makeDocument("huge", hugeText, hugeText, 2, true,
                                  Value::array({}));
  Shard::WriteBatch batch(shard);
  batch.upsertDocument(
      "small", small,
      {fieldPostings("title", {termPostings("small", 1, {0})})});
  batch.upsertDocument(
      "huge", huge,
      {fieldPostings("title", {termPostings("huge", 1, {0})})});
  EXPECT_THROW(batch.commit(), std::runtime_error);
  EXPECT_EQ(shard.documentCount(), 0u);
  EXPECT_FALSE(shard.getDocument("small").has_value());
  EXPECT_FALSE(shard.getDocument("huge").has_value());
  EXPECT_TRUE(shard.listTerms("title").empty());
}

TEST_F(ShardTest, RandomizedModelConsistency) {
  constexpr size_t kDocs = 200;
  constexpr int kOperations = 200;
  std::mt19937_64 rng(20261221);
  auto shard = std::make_unique<Shard>(path_.string(), makeSchema());
  std::vector<std::optional<RandomDoc>> docs(kDocs);
  {
    Shard::WriteBatch batch(*shard);
    for (size_t i = 0; i < kDocs; ++i) {
      const std::string id = "doc-" + std::to_string(i);
      RandomDoc doc = makeRandomDoc(id, rng);
      batch.upsertDocument(id, doc.value, {titlePostings(doc.positions)});
      docs[i] = std::move(doc);
    }
    batch.commit();
  }

  const auto verify = [&]() {
    std::map<std::string, uint64_t> ordinals;
    size_t present = 0;
    for (size_t i = 0; i < kDocs; ++i) {
      if (!docs[i].has_value()) continue;
      const std::string id = "doc-" + std::to_string(i);
      const auto stored = shard->getDocument(id);
      if (!stored.has_value()) {
        ADD_FAILURE() << "missing document " << id;
        continue;
      }
      EXPECT_TRUE(stored->fields == docs[i]->value) << id;
      ordinals[id] = stored->docId;
      ++present;
    }
    EXPECT_EQ(shard->documentCount(), present);

    std::map<std::string, std::map<uint64_t, std::vector<uint32_t>>> expected;
    std::map<std::string, TermStats> expectedStats;
    std::set<uint64_t> seenOrdinals;
    for (size_t i = 0; i < kDocs; ++i) {
      if (!docs[i].has_value()) continue;
      const std::string id = "doc-" + std::to_string(i);
      const auto ordinalIt = ordinals.find(id);
      if (ordinalIt == ordinals.end()) continue;
      if (!seenOrdinals.insert(ordinalIt->second).second) {
        ADD_FAILURE() << "duplicate internal ordinal " << ordinalIt->second;
      }
      for (const auto& item : docs[i]->positions) {
        expected[item.first][ordinalIt->second] = item.second;
        ++expectedStats[item.first].docFreq;
        expectedStats[item.first].totalFreq += item.second.size();
      }
    }

    const std::vector<std::string> terms = {
        "common", "t0", "t1", "t2", "t3", "t4", "t5", "t6", "t7", "absent"};
    for (const std::string& term : terms) {
      const auto postings = shard->getPostings("title", term);
      const auto expectedIt = expected.find(term);
      if (expectedIt == expected.end()) {
        EXPECT_TRUE(postings.empty()) << term;
        EXPECT_FALSE(shard->getTermStats("title", term).has_value()) << term;
      } else {
        if (postings.size() != expectedIt->second.size()) {
          ADD_FAILURE() << term << ": expected " << expectedIt->second.size()
                        << " postings, got " << postings.size();
        } else {
          size_t i = 0;
          for (const auto& expectedPosting : expectedIt->second) {
            EXPECT_EQ(postings[i].docId, expectedPosting.first) << term;
            EXPECT_EQ(postings[i].frequency,
                      static_cast<uint32_t>(expectedPosting.second.size()))
                << term;
            EXPECT_EQ(postings[i].positions, expectedPosting.second) << term;
            ++i;
          }
        }
        const auto stats = shard->getTermStats("title", term);
        EXPECT_TRUE(stats.has_value()) << term;
        if (stats.has_value()) {
          EXPECT_EQ(stats->docFreq, expectedStats[term].docFreq) << term;
          EXPECT_EQ(stats->totalFreq, expectedStats[term].totalFreq) << term;
        }
      }
    }

    const auto listed = shard->listTerms("title");
    if (listed.size() != expected.size()) {
      ADD_FAILURE() << "expected " << expected.size() << " terms, got "
                    << listed.size();
    } else {
      size_t i = 0;
      for (const auto& item : expected) {
        EXPECT_EQ(listed[i].term, item.first);
        EXPECT_EQ(listed[i].stats.docFreq,
                  expectedStats[item.first].docFreq);
        EXPECT_EQ(listed[i].stats.totalFreq,
                  expectedStats[item.first].totalFreq);
        ++i;
      }
    }
  };

  verify();
  for (int op = 0; op < kOperations; ++op) {
    const size_t opCount = 1 + static_cast<size_t>(rng() % 4);
    std::vector<size_t> chosen;
    while (chosen.size() < opCount) {
      const size_t index = static_cast<size_t>(rng() % kDocs);
      if (std::find(chosen.begin(), chosen.end(), index) == chosen.end()) {
        chosen.push_back(index);
      }
    }
    const bool useBatch = chosen.size() > 1 || (rng() % 2) == 0;
    if (useBatch) {
      Shard::WriteBatch batch(*shard);
      for (const size_t index : chosen) {
        const std::string id = "doc-" + std::to_string(index);
        if (docs[index].has_value()) {
          const uint64_t action = rng() % 10;
          if (action < 5) {
            RandomDoc doc = makeRandomDoc(id, rng);
            batch.upsertDocument(id, doc.value,
                                 {titlePostings(doc.positions)});
            docs[index] = std::move(doc);
          } else if (action < 8) {
            batch.removeDocument(id);
            docs[index].reset();
          }
        } else if (rng() % 10 < 8) {
          RandomDoc doc = makeRandomDoc(id, rng);
          batch.upsertDocument(id, doc.value,
                               {titlePostings(doc.positions)});
          docs[index] = std::move(doc);
        }
      }
      batch.commit();
    } else {
      const size_t index = chosen.front();
      const std::string id = "doc-" + std::to_string(index);
      if (docs[index].has_value()) {
        const uint64_t action = rng() % 10;
        if (action < 5) {
          RandomDoc doc = makeRandomDoc(id, rng);
          shard->upsertDocument(id, doc.value,
                               {titlePostings(doc.positions)});
          docs[index] = std::move(doc);
        } else if (action < 8) {
          EXPECT_TRUE(shard->removeDocument(id));
          docs[index].reset();
        }
      } else if (rng() % 10 < 8) {
        RandomDoc doc = makeRandomDoc(id, rng);
        shard->upsertDocument(id, doc.value,
                             {titlePostings(doc.positions)});
        docs[index] = std::move(doc);
      }
    }
    if (op % 10 == 0) verify();
  }
  verify();
  shard.reset();
  shard = std::make_unique<Shard>(path_.string(), makeSchema());
  verify();
}

TEST_F(ShardTest, RemovingMultiBlockTermClearsDictionary) {
  Shard shard(path_.string(), makeSchema());
  constexpr size_t kDocs = 300;
  {
    Shard::WriteBatch batch(shard);
    for (size_t i = 0; i < kDocs; ++i) {
      const std::string id = "doc-" + std::to_string(i);
      batch.upsertDocument(
          id,
          makeDocument(id, "title", "body", static_cast<int64_t>(i), true,
                       Value::array({})),
          {fieldPostings("title", {termPostings("multi", 1, {0})})});
    }
    batch.commit();
  }
  EXPECT_EQ(shard.getPostings("title", "multi").size(), kDocs);
  {
    Shard::WriteBatch batch(shard);
    for (size_t i = 0; i < kDocs; ++i) {
      batch.removeDocument("doc-" + std::to_string(i));
    }
    batch.commit();
  }
  EXPECT_EQ(shard.documentCount(), 0u);
  EXPECT_TRUE(shard.getPostings("title", "multi").empty());
  EXPECT_FALSE(shard.getTermStats("title", "multi").has_value());
  EXPECT_TRUE(shard.listTerms("title").empty());
}

TEST_F(ShardTest, EmptyAndBinaryTermsAcrossBlockDeletion) {
  Shard shard(path_.string(), makeSchema());
  constexpr size_t kDocs = 300;
  constexpr size_t kRemoved = 100;
  const std::string binaryTerm("a\0b", 3);
  {
    Shard::WriteBatch batch(shard);
    for (size_t i = 0; i < kDocs; ++i) {
      const std::string id = "doc-" + std::to_string(i);
      batch.upsertDocument(
          id,
          makeDocument(id, "title", "body", static_cast<int64_t>(i), true,
                       Value::array({})),
          {fieldPostings("title", {termPostings("", 1, {0}),
                                   termPostings(binaryTerm, 1, {1})})});
    }
    batch.commit();
  }
  for (const std::string& term : {std::string(), binaryTerm}) {
    const auto postings = shard.getPostings("title", term);
    ASSERT_EQ(postings.size(), kDocs);
    EXPECT_EQ(postings.front().docId, 0u);
    EXPECT_EQ(postings.back().docId, kDocs - 1);
    const auto stats = shard.getTermStats("title", term);
    ASSERT_TRUE(stats.has_value());
    EXPECT_EQ(stats->docFreq, kDocs);
    EXPECT_EQ(stats->totalFreq, kDocs);
  }
  {
    Shard::WriteBatch batch(shard);
    for (size_t i = 0; i < kRemoved; ++i) {
      batch.removeDocument("doc-" + std::to_string(i));
    }
    batch.commit();
  }
  EXPECT_EQ(shard.documentCount(), kDocs - kRemoved);
  for (const std::string& term : {std::string(), binaryTerm}) {
    const auto postings = shard.getPostings("title", term);
    ASSERT_EQ(postings.size(), kDocs - kRemoved);
    EXPECT_EQ(postings.front().docId, kRemoved);
    EXPECT_EQ(postings.back().docId, kDocs - 1);
    for (size_t i = 1; i < postings.size(); ++i) {
      EXPECT_LT(postings[i - 1].docId, postings[i].docId);
    }
    const auto stats = shard.getTermStats("title", term);
    ASSERT_TRUE(stats.has_value());
    EXPECT_EQ(stats->docFreq, kDocs - kRemoved);
    EXPECT_EQ(stats->totalFreq, kDocs - kRemoved);
  }
  const auto listed = shard.listTerms("title");
  ASSERT_EQ(listed.size(), 2u);
  EXPECT_TRUE(listed[0].term.empty());
  EXPECT_EQ(listed[1].term, binaryTerm);
}

TEST_F(ShardTest, IdenticalUpdatesSkipWritesAndBatchUpdatesApply) {
  constexpr size_t kDocs = 150;
  Shard shard(path_.string(), makeSchema());
  const auto postingsFor = [](const std::string& unique) {
    return std::vector<FieldPostings>{
        fieldPostings("title", {termPostings("common", 1, {0}),
                                termPostings(unique, 1, {1})})};
  };
  {
    Shard::WriteBatch batch(shard);
    for (size_t i = 0; i < kDocs; ++i) {
      const std::string id = "doc-" + std::to_string(i);
      batch.upsertDocument(
          id,
          makeDocument(id, "title", "body", static_cast<int64_t>(i), true,
                       Value::array({})),
          postingsFor("u" + std::to_string(i)));
    }
    batch.commit();
  }
  EXPECT_EQ(shard.documentCount(), kDocs);
  auto stats = shard.getTermStats("title", "common");
  ASSERT_TRUE(stats.has_value());
  EXPECT_EQ(stats->docFreq, kDocs);
  EXPECT_EQ(stats->totalFreq, kDocs);

  {
    Shard::WriteBatch batch(shard);
    batch.upsertDocument(
        "doc-10",
        makeDocument("doc-10", "title", "changed", 1000, true,
                     Value::array({})),
        postingsFor("u10"));
    batch.upsertDocument(
        "doc-11",
        makeDocument("doc-11", "title", "changed", 11, true,
                     Value::array({})),
        {fieldPostings("title", {termPostings("common", 2, {0, 1})})});
    batch.upsertDocument(
        "doc-12",
        makeDocument("doc-12", "title", "changed", 12, true,
                     Value::array({"z"})),
        postingsFor("u12"));
    batch.upsertDocument(
        "doc-140",
        makeDocument("doc-140", "title", "changed", 1400, true,
                     Value::array({})),
        postingsFor("u140"));
    batch.upsertDocument(
        "doc-149",
        makeDocument("doc-149", "title", "changed", 149, true,
                     Value::array({})),
        {fieldPostings("title", {termPostings("common", 1, {0})})});
    batch.commit();
  }

  EXPECT_EQ(shard.documentCount(), kDocs);
  const auto stored10 = shard.getDocument("doc-10");
  ASSERT_TRUE(stored10.has_value());
  EXPECT_EQ(stored10->docId, 10u);
  EXPECT_EQ(stored10->fields["views"], Value(1000));
  const auto common = shard.getPostings("title", "common");
  ASSERT_EQ(common.size(), kDocs);
  for (size_t i = 1; i < common.size(); ++i) {
    EXPECT_LT(common[i - 1].docId, common[i].docId);
  }
  EXPECT_EQ(common[10].docId, 10u);
  EXPECT_EQ(common[10].frequency, 1u);
  EXPECT_EQ(common[11].docId, 11u);
  EXPECT_EQ(common[11].frequency, 2u);
  EXPECT_EQ(common[11].positions, (std::vector<uint32_t>{0, 1}));
  stats = shard.getTermStats("title", "common");
  ASSERT_TRUE(stats.has_value());
  EXPECT_EQ(stats->docFreq, kDocs);
  EXPECT_EQ(stats->totalFreq, kDocs + 1);
  EXPECT_FALSE(shard.getTermStats("title", "u11").has_value());
  EXPECT_FALSE(shard.getTermStats("title", "u149").has_value());
  EXPECT_TRUE(shard.getTermStats("title", "u10").has_value());
  const auto terms = shard.listTerms("title");
  EXPECT_EQ(terms.size(), kDocs - 1);

  // A single identical update still changes the stored document, but must
  // not disturb the posting block or term statistics.
  shard.upsertDocument(
      "doc-20",
      makeDocument("doc-20", "title", "changed-noop", 2000, true,
                   Value::array({})),
      postingsFor("u20"));
  const auto stored20 = shard.getDocument("doc-20");
  ASSERT_TRUE(stored20.has_value());
  EXPECT_EQ(stored20->docId, 20u);
  EXPECT_EQ(stored20->fields["views"], Value(2000));
  const auto commonAfter = shard.getPostings("title", "common");
  ASSERT_EQ(commonAfter.size(), kDocs);
  EXPECT_EQ(commonAfter[20].docId, 20u);
  EXPECT_EQ(commonAfter[20].frequency, 1u);
  EXPECT_EQ(commonAfter[20].positions, (std::vector<uint32_t>{0}));
  stats = shard.getTermStats("title", "common");
  ASSERT_TRUE(stats.has_value());
  EXPECT_EQ(stats->docFreq, kDocs);
  EXPECT_EQ(stats->totalFreq, kDocs + 1);
}

TEST_F(ShardTest, SyncDisabledStillPersistsCommittedData) {
  ShardOptions options;
  options.syncWrites = false;
  {
    Shard shard(path_.string(), makeSchema(), options);
    const Value document = makeDocument("doc-1", "title", "body", 1, true,
                                        Value::array({}));
    shard.upsertDocument(
        "doc-1", document,
        {fieldPostings("title", {termPostings("term", 1, {0})})});
  }
  {
    Shard shard(path_.string(), makeSchema());
    EXPECT_EQ(shard.documentCount(), 1u);
    EXPECT_TRUE(shard.getDocument("doc-1").has_value());
    EXPECT_EQ(shard.getPostings("title", "term").size(), 1u);
  }
}

TEST_F(ShardTest, CompactsToNewEnvironment) {
  const std::filesystem::path nonEmpty(path_.string() + "-nonempty");
  std::filesystem::remove_all(nonEmpty);
  std::filesystem::create_directories(nonEmpty / "child");
  constexpr size_t kDocs = 200;
  {
    Shard shard(path_.string(), makeSchema());
    Shard::WriteBatch batch(shard);
    for (size_t i = 0; i < kDocs; ++i) {
      const std::string id = "doc-" + std::to_string(i);
      const Value document =
          makeDocument(id, "title", "body", static_cast<int64_t>(i), true,
                       Value::array({}));
      batch.upsertDocument(
          id, document,
          {fieldPostings("title", {termPostings("common", 1, {0})})});
    }
    batch.commit();
    {
      Shard::WriteBatch churn(shard);
      churn.upsertDocument(
          "doc-10",
          makeDocument("doc-10", "updated", "body", 10, true,
                       Value::array({})),
          {fieldPostings("title", {termPostings("common", 2, {0, 1})})});
      churn.removeDocument("doc-199");
      churn.commit();
    }
    EXPECT_THROW(shard.compactTo(nonEmpty.string()), std::invalid_argument);
    EXPECT_NO_THROW(shard.compactTo(compactPath_.string()));
    EXPECT_GT(std::filesystem::file_size(compactPath_ / "data.mdb"), 0u);
  }
  {
    Shard compacted(compactPath_.string(), makeSchema());
    EXPECT_EQ(compacted.documentCount(), kDocs - 1);
    const auto postings = compacted.getPostings("title", "common");
    ASSERT_EQ(postings.size(), kDocs - 1);
    EXPECT_EQ(postings.front().docId, 0u);
    EXPECT_EQ(postings.back().docId, kDocs - 2);
    EXPECT_EQ(postings[10].frequency, 2u);
    const auto stats = compacted.getTermStats("title", "common");
    ASSERT_TRUE(stats.has_value());
    EXPECT_EQ(stats->docFreq, kDocs - 1);
    EXPECT_EQ(stats->totalFreq, kDocs);
    const auto document = compacted.getDocument("doc-10");
    ASSERT_TRUE(document.has_value());
    EXPECT_EQ(document->fields["views"], Value(10));
  }
  std::filesystem::remove_all(nonEmpty);
}

}  // namespace
}  // namespace moko
