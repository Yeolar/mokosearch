#include "moko/search/SearchEngine.h"

#include <cmath>
#include <cstdint>
#include <filesystem>
#include <limits>
#include <set>
#include <stdexcept>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include <gtest/gtest.h>
#include <unistd.h>

#include "moko/record/DataType.h"
#include "moko/record/RecordMeta.h"
#include "moko/record/Value.h"
#include "moko/search/Analyzer.h"

namespace moko {
namespace search {
namespace {

FieldOptions fieldOptions(std::string name,
                          AnalyzerType analyzer = AnalyzerType::Standard,
                          double weight = 1.0) {
  FieldOptions options;
  options.name = std::move(name);
  options.analyzer = analyzer;
  options.weight = weight;
  return options;
}

RecordMeta searchSchema() {
  RecordMeta schema;
  schema.addField("id", DataType::String);
  schema.addField("title", DataType::String);
  schema.addField("body", DataType::String);
  schema.addField("tags", DataType::String, 0, 0);
  schema.addField("year", DataType::Int32);
  schema.addField("note", DataType::String);
  return schema;
}

SearchOptions searchOptions() {
  SearchOptions options;
  options.schema = searchSchema();
  options.primaryKey = "id";
  options.fields = {
      fieldOptions("title", AnalyzerType::Standard, 2.0),
      fieldOptions("body"),
      fieldOptions("tags"),
  };
  return options;
}

Value makeDoc(std::string id, std::string title, std::string body,
              Value tags, int64_t year = 2024, std::string note = "") {
  return Value::object({{"id", std::move(id)},
                        {"title", std::move(title)},
                        {"body", std::move(body)},
                        {"tags", std::move(tags)},
                        {"year", year},
                        {"note", std::move(note)}});
}

SearchRequest makeRequest(std::string query, std::string defaultOperator = "or",
                          size_t limit = 10, size_t offset = 0) {
  SearchRequest request;
  request.query = std::move(query);
  request.defaultOperator = std::move(defaultOperator);
  request.limit = limit;
  request.offset = offset;
  return request;
}

SearchResponse runSearch(const SearchEngine& engine, std::string query,
                         std::string defaultOperator = "or",
                         size_t limit = 10, size_t offset = 0) {
  return engine.search(makeRequest(std::move(query),
                                   std::move(defaultOperator), limit,
                                   offset));
}

std::vector<std::string> hitIds(const SearchResponse& response) {
  std::vector<std::string> ids;
  ids.reserve(response.hits.size());
  for (const SearchHit& hit : response.hits) {
    ids.push_back(hit.id);
  }
  return ids;
}

std::set<std::string> idSet(const SearchResponse& response) {
  std::set<std::string> result;
  for (const SearchHit& hit : response.hits) {
    result.insert(hit.id);
  }
  return result;
}

void expectIds(const SearchResponse& response,
               std::initializer_list<const char*> expected) {
  std::set<std::string> actual = idSet(response);
  std::set<std::string> wanted;
  for (const char* id : expected) {
    wanted.insert(id);
  }
  EXPECT_EQ(actual, wanted);
}

bool hasWarning(const SearchResponse& response, std::string_view text) {
  for (const std::string& warning : response.warnings) {
    if (warning.find(text) != std::string::npos) {
      return true;
    }
  }
  return false;
}

class SearchEngineTest : public ::testing::Test {
 protected:
  void SetUp() override {
    const auto* info = ::testing::UnitTest::GetInstance()->current_test_info();
    path_ = std::filesystem::temp_directory_path() /
            ("moko-search-test-" + std::to_string(::getpid()) + "-" +
             info->name());
    std::error_code error;
    std::filesystem::remove_all(path_, error);
  }

  void TearDown() override {
    std::error_code error;
    std::filesystem::remove_all(path_, error);
  }

  std::filesystem::path path_;
};

TEST_F(SearchEngineTest, IndexesAndRetrievesWithPagination) {
  SearchEngine engine(path_.string(), searchOptions());
  EXPECT_EQ(engine.documentCount(), 0u);
  EXPECT_EQ(engine.options().primaryKey, "id");

  const Value d1 = makeDoc("d1", "Alpha beta", "alpha alpha gamma",
                           Value::array({"alpha"}), 2024, "first");
  const Value d2 = makeDoc("d2", "Beta", "alpha delta",
                           Value::array({"delta"}), 2023, "second");
  const Value d3 = makeDoc("d3", "Gamma", "beta delta",
                           Value::array({"beta"}), 2022, "third");
  engine.putDocument(d1);
  engine.putDocument(d2);
  engine.putDocument(d3);
  EXPECT_EQ(engine.documentCount(), 3u);
  EXPECT_EQ(engine.shard().documentCount(), 3u);

  const SearchResponse alpha = runSearch(engine, "alpha");
  EXPECT_TRUE(alpha.warnings.empty());
  EXPECT_EQ(alpha.total, 2u);
  ASSERT_EQ(alpha.hits.size(), 2u);
  EXPECT_EQ(alpha.hits[0].id, "d1");
  EXPECT_EQ(alpha.hits[0].docId, 0u);
  EXPECT_EQ(alpha.hits[1].id, "d2");
  EXPECT_GT(alpha.hits[0].score, alpha.hits[1].score);
  EXPECT_GT(alpha.hits[1].score, 0.0);
  EXPECT_EQ(alpha.hits[0].fields, d1);

  const SearchResponse firstPage = runSearch(engine, "alpha", "or", 1, 0);
  EXPECT_EQ(firstPage.total, 2u);
  ASSERT_EQ(firstPage.hits.size(), 1u);
  EXPECT_EQ(firstPage.hits[0].id, "d1");

  const SearchResponse secondPage = runSearch(engine, "alpha", "or", 1, 1);
  EXPECT_EQ(secondPage.total, 2u);
  ASSERT_EQ(secondPage.hits.size(), 1u);
  EXPECT_EQ(secondPage.hits[0].id, "d2");

  const SearchResponse beyond = runSearch(engine, "alpha", "or", 10, 5);
  EXPECT_EQ(beyond.total, 2u);
  EXPECT_TRUE(beyond.hits.empty());

  const SearchResponse zeroLimit = runSearch(engine, "alpha", "or", 0, 0);
  EXPECT_EQ(zeroLimit.total, 2u);
  EXPECT_TRUE(zeroLimit.hits.empty());

  const SearchResponse phrase = runSearch(engine, "\"alpha beta\"");
  EXPECT_EQ(phrase.total, 1u);
  EXPECT_EQ(hitIds(phrase), (std::vector<std::string>{"d1"}));

  const SearchResponse all = runSearch(engine, "*");
  EXPECT_EQ(all.total, 3u);
  EXPECT_EQ(hitIds(all), (std::vector<std::string>{"d1", "d2", "d3"}));
  for (const SearchHit& hit : all.hits) {
    EXPECT_EQ(hit.score, 0.0);
  }

  const SearchResponse empty = runSearch(engine, "");
  EXPECT_EQ(empty.total, 3u);
  EXPECT_EQ(hitIds(empty), (std::vector<std::string>{"d1", "d2", "d3"}));
}

TEST_F(SearchEngineTest, Bm25MatchesFormula) {
  RecordMeta schema;
  schema.addField("id", DataType::String);
  schema.addField("body", DataType::String);
  SearchOptions options;
  options.schema = schema;
  options.primaryKey = "id";
  options.fields = {fieldOptions("body")};
  options.k1 = 1.2;
  options.b = 0.75;

  SearchEngine engine(path_.string(), options);
  engine.putDocument(
      Value::object({{"id", "d1"}, {"body", "alpha alpha beta"}}));
  engine.putDocument(Value::object(
      {{"id", "d2"}, {"body", "alpha beta gamma delta"}}));
  engine.putDocument(Value::object(
      {{"id", "d3"}, {"body", "beta gamma delta epsilon"}}));

  const double df = 2.0;
  const double n = 3.0;
  const double avgdl = (3.0 + 4.0 + 4.0) / 3.0;
  const double idf = std::log(1.0 + (n - df + 0.5) / (df + 0.5));
  const auto bm25 = [&](double tf, double dl) {
    const double k1 = 1.2;
    const double b = 0.75;
    return idf * tf * (k1 + 1.0) /
           (tf + k1 * (1.0 - b + b * dl / avgdl));
  };

  const SearchResponse response = runSearch(engine, "alpha");
  ASSERT_EQ(response.total, 2u);
  ASSERT_EQ(response.hits.size(), 2u);
  EXPECT_EQ(response.hits[0].id, "d1");
  EXPECT_EQ(response.hits[1].id, "d2");
  EXPECT_NEAR(response.hits[0].score, bm25(2.0, 3.0), 1e-12);
  EXPECT_NEAR(response.hits[1].score, bm25(1.0, 4.0), 1e-12);

  const SearchResponse beta = runSearch(engine, "beta", "or", 2, 1);
  EXPECT_EQ(beta.total, 3u);
  EXPECT_EQ(beta.hits.size(), 2u);
}

TEST_F(SearchEngineTest, BooleanFieldScopeAndNegation) {
  RecordMeta schema;
  schema.addField("id", DataType::String);
  schema.addField("title", DataType::String);
  schema.addField("body", DataType::String);
  SearchOptions options;
  options.schema = schema;
  options.primaryKey = "id";
  options.fields = {fieldOptions("title"), fieldOptions("body")};

  SearchEngine engine(path_.string(), options);
  engine.putDocument(Value::object(
      {{"id", "d1"}, {"title", "alpha beta"}, {"body", "gamma"}}));
  engine.putDocument(Value::object(
      {{"id", "d2"}, {"title", "alpha"}, {"body", "gamma"}}));
  engine.putDocument(Value::object(
      {{"id", "d3"}, {"title", "beta"}, {"body", "beta"}}));
  engine.putDocument(Value::object(
      {{"id", "d4"}, {"title", "gamma"}, {"body", "gamma"}}));

  expectIds(runSearch(engine, "alpha OR beta"), {"d1", "d2", "d3"});
  expectIds(runSearch(engine, "alpha AND beta"), {"d1"});
  expectIds(runSearch(engine, "alpha beta"), {"d1", "d2", "d3"});
  expectIds(runSearch(engine, "alpha beta", "and"), {"d1"});

  expectIds(runSearch(engine, "alpha -beta"), {"d2"});
  expectIds(runSearch(engine, "alpha NOT beta"), {"d2"});
  expectIds(runSearch(engine, "alpha OR -beta"), {"d1", "d2", "d4"});
  expectIds(runSearch(engine, "(alpha OR beta) AND -gamma"), {"d3"});

  const SearchResponse notAlpha = runSearch(engine, "NOT alpha");
  EXPECT_EQ(notAlpha.total, 2u);
  EXPECT_EQ(hitIds(notAlpha), (std::vector<std::string>{"d3", "d4"}));
  for (const SearchHit& hit : notAlpha.hits) {
    EXPECT_EQ(hit.score, 0.0);
  }
  const SearchResponse orNot =
      runSearch(engine, "alpha OR -beta");
  ASSERT_EQ(orNot.hits.size(), 3u);
  EXPECT_EQ(orNot.hits.back().id, "d4");
  EXPECT_EQ(orNot.hits.back().score, 0.0);

  expectIds(runSearch(engine, "title:alpha"), {"d1", "d2"});
  expectIds(runSearch(engine, "body:beta"), {"d3"});
  expectIds(runSearch(engine, "title:alpha AND title:beta"), {"d1"});
  expectIds(runSearch(engine, "title:alpha AND body:gamma"), {"d1", "d2"});
  expectIds(runSearch(engine, "title:(alpha OR beta) AND body:gamma"),
            {"d1", "d2"});
  expectIds(runSearch(engine, "title:*"), {"d1", "d2", "d3", "d4"});
  expectIds(runSearch(engine, "*"), {"d1", "d2", "d3", "d4"});

  const SearchResponse unknown = runSearch(engine, "unknown:alpha");
  EXPECT_EQ(unknown.total, 0u);
  EXPECT_TRUE(hasWarning(unknown, "unknown field"));

  const SearchResponse notSearchable = runSearch(engine, "id:alpha");
  EXPECT_EQ(notSearchable.total, 0u);
  EXPECT_TRUE(hasWarning(notSearchable, "not searchable"));

  const SearchResponse malformed = runSearch(engine, "alpha AND");
  EXPECT_EQ(malformed.total, 0u);
  EXPECT_FALSE(malformed.warnings.empty());
}

TEST_F(SearchEngineTest, PhrasesPrefixesAndArrayBoundaries) {
  SearchEngine engine(path_.string(), searchOptions());
  engine.putDocument(makeDoc("p1", "quick brown fox",
                             "quick brown fox jumps",
                             Value::array({"quick", "brown"})));
  engine.putDocument(makeDoc("p2", "quick fox brown", "quick fox jumps",
                             Value::array({"quick", "fox"})));
  engine.putDocument(makeDoc("p3", "brown quick fox", "brown quick",
                             Value::array({"brown", "quick"})));
  engine.putDocument(makeDoc("p4", "quick", "slow brown",
                             Value::array({"quick brown"})));

  expectIds(runSearch(engine, "\"quick brown\""), {"p1", "p4"});
  expectIds(runSearch(engine, "body:\"quick brown\""), {"p1"});
  expectIds(runSearch(engine, "title:\"quick brown\""), {"p1"});
  expectIds(runSearch(engine, "tags:\"quick brown\""), {"p4"});
  expectIds(runSearch(engine, "body:\"quick fox\""), {"p2"});
  expectIds(runSearch(engine, "\"quick\""), {"p1", "p2", "p3", "p4"});

  expectIds(runSearch(engine, "jump*"), {"p1", "p2"});
  expectIds(runSearch(engine, "body:jump*"), {"p1", "p2"});
  expectIds(runSearch(engine, "qui*"), {"p1", "p2", "p3", "p4"});
  expectIds(runSearch(engine, "tags:qui*"), {"p1", "p2", "p3", "p4"});

  // A phrase must not span two array elements even when they are adjacent.
  expectIds(runSearch(engine, "tags:\"quick brown\" AND tags:brown"), {"p4"});
}

TEST_F(SearchEngineTest, FieldWeightsAffectRanking) {
  RecordMeta schema;
  schema.addField("id", DataType::String);
  schema.addField("title", DataType::String);
  schema.addField("body", DataType::String);
  SearchOptions options;
  options.schema = schema;
  options.primaryKey = "id";
  options.fields = {fieldOptions("title", AnalyzerType::Standard, 2.0),
                    fieldOptions("body", AnalyzerType::Standard, 1.0)};

  SearchEngine engine(path_.string(), options);
  engine.putDocument(Value::object(
      {{"id", "w1"}, {"title", "alpha"}, {"body", "none"}}));
  engine.putDocument(Value::object(
      {{"id", "w2"}, {"title", "none"}, {"body", "alpha"}}));

  const SearchResponse response = runSearch(engine, "alpha");
  ASSERT_EQ(response.total, 2u);
  ASSERT_EQ(response.hits.size(), 2u);
  EXPECT_EQ(response.hits[0].id, "w1");
  EXPECT_EQ(response.hits[1].id, "w2");
  EXPECT_NEAR(response.hits[0].score, 2.0 * response.hits[1].score, 1e-12);
}

TEST_F(SearchEngineTest, PrefixTruncationWarns) {
  RecordMeta schema;
  schema.addField("id", DataType::String);
  schema.addField("body", DataType::String);
  SearchOptions options;
  options.schema = schema;
  options.primaryKey = "id";
  options.fields = {fieldOptions("body")};
  options.maxPrefixTerms = 1;

  SearchEngine engine(path_.string(), options);
  engine.putDocument(Value::object({{"id", "a"}, {"body", "apple"}}));
  engine.putDocument(Value::object({{"id", "b"}, {"body", "apply"}}));

  const SearchResponse response = runSearch(engine, "app*");
  EXPECT_EQ(response.total, 1u);
  ASSERT_EQ(response.hits.size(), 1u);
  EXPECT_EQ(response.hits[0].id, "a");
  EXPECT_TRUE(hasWarning(response, "prefix 'app'"));
  EXPECT_TRUE(hasWarning(response, "matched 2 terms"));
}

TEST_F(SearchEngineTest, CjkBigramAnalyzerIntegration) {
  RecordMeta schema;
  schema.addField("id", DataType::String);
  schema.addField("body", DataType::String);
  SearchOptions options;
  options.schema = schema;
  options.primaryKey = "id";
  options.fields = {fieldOptions("body", AnalyzerType::CjkBigram)};

  SearchEngine engine(path_.string(), options);
  engine.putDocument(Value::object({{"id", "c1"}, {"body", "无线耳机"}}));
  engine.putDocument(Value::object({{"id", "c2"}, {"body", "蓝牙耳机"}}));
  engine.putDocument(Value::object({{"id", "c3"}, {"body", "无线充电"}}));
  engine.putDocument(Value::object({{"id", "c4"}, {"body", "中"}}));

  expectIds(runSearch(engine, "body:耳机"), {"c1", "c2"});
  expectIds(runSearch(engine, "body:无线"), {"c1", "c3"});
  expectIds(runSearch(engine, "body:\"无线耳机\""), {"c1"});
  // A bare CJK term is OR over its bigrams.
  expectIds(runSearch(engine, "body:无线耳机"), {"c1", "c2", "c3"});
  expectIds(runSearch(engine, "body:中"), {"c4"});
}

TEST_F(SearchEngineTest, EnglishAnalyzerIntegration) {
  RecordMeta schema;
  schema.addField("id", DataType::String);
  schema.addField("body", DataType::String);
  SearchOptions options;
  options.schema = schema;
  options.primaryKey = "id";
  options.fields = {fieldOptions("body", AnalyzerType::English)};

  SearchEngine engine(path_.string(), options);
  engine.putDocument(
      Value::object({{"id", "e1"}, {"body", "The quick brown docs"}}));
  engine.putDocument(Value::object(
      {{"id", "e2"}, {"body", "Quick stories about running"}}));
  engine.putDocument(
      Value::object({{"id", "e3"}, {"body", "中文 quick docs"}}));

  expectIds(runSearch(engine, "body:docs"), {"e1", "e3"});
  expectIds(runSearch(engine, "body:doc"), {"e1", "e3"});
  expectIds(runSearch(engine, "body:story"), {"e2"});
  expectIds(runSearch(engine, "body:quick"), {"e1", "e2", "e3"});
  expectIds(runSearch(engine, "body:\"quick docs\""), {"e3"});
  EXPECT_EQ(runSearch(engine, "body:the").total, 0u);
}

TEST_F(SearchEngineTest, DefaultFieldsAndFieldExistence) {
  SearchOptions options;
  options.schema = searchSchema();
  options.primaryKey = "id";
  // `fields` is empty: all string fields except the primary key.
  SearchEngine engine(path_.string(), options);

  engine.putDocument(makeDoc("a", "Title A", "alpha",
                             Value::array({"alpha"}), 2024, "hidden"));
  engine.putDocument(Value::object({{"id", "b"}, {"body", "beta"}}));
  engine.putDocument(Value::object({{"id", "c"},
                                    {"title", "Title C"},
                                    {"body", "alpha"},
                                    {"tags", Value::array({"gamma"})}}));

  expectIds(runSearch(engine, "alpha"), {"a", "c"});
  expectIds(runSearch(engine, "hidden"), {"a"});
  expectIds(runSearch(engine, "title:*"), {"a", "c"});
  expectIds(runSearch(engine, "body:*"), {"a", "b", "c"});
  expectIds(runSearch(engine, "note:*"), {"a"});
  expectIds(runSearch(engine, "tags:*"), {"a", "c"});
  expectIds(runSearch(engine, "*"), {"a", "b", "c"});
  // Existence queries work on non-searchable schema fields too.
  expectIds(runSearch(engine, "id:*"), {"a", "b", "c"});

  const SearchResponse idTerm = runSearch(engine, "id:a");
  EXPECT_EQ(idTerm.total, 0u);
  EXPECT_TRUE(hasWarning(idTerm, "not searchable"));

  const SearchResponse unknownField = runSearch(engine, "nope:*");
  EXPECT_EQ(unknownField.total, 0u);
  EXPECT_TRUE(hasWarning(unknownField, "unknown field"));
}

TEST_F(SearchEngineTest, UpdatesDeletesReopenAndWarnings) {
  {
    SearchEngine engine(path_.string(), searchOptions());

    engine.putDocument(makeDoc("d1", "alpha old", "alpha old",
                               Value::array({"old"})));
    engine.putDocument(makeDoc("d2", "alpha keep", "alpha keep",
                               Value::array({"keep"})));
    expectIds(runSearch(engine, "alpha"), {"d1", "d2"});

    engine.putDocument(makeDoc("d1", "beta new", "beta new",
                               Value::array({"new"})));
    expectIds(runSearch(engine, "alpha"), {"d2"});
    const SearchResponse beta = runSearch(engine, "beta");
    ASSERT_EQ(beta.total, 1u);
    EXPECT_EQ(beta.hits[0].id, "d1");
    EXPECT_EQ(beta.hits[0].docId, 0u);

    EXPECT_TRUE(engine.removeDocument("d2"));
    EXPECT_FALSE(engine.removeDocument("d2"));
    EXPECT_THROW(engine.removeDocument(""), std::invalid_argument);
    EXPECT_EQ(runSearch(engine, "alpha").total, 0u);
    EXPECT_EQ(engine.documentCount(), 1u);

    const SearchResponse unknown = runSearch(engine, "unknown:alpha");
    EXPECT_EQ(unknown.total, 0u);
    EXPECT_TRUE(hasWarning(unknown, "unknown field"));
    const SearchResponse notSearchable = runSearch(engine, "note:alpha");
    EXPECT_EQ(notSearchable.total, 0u);
    EXPECT_TRUE(hasWarning(notSearchable, "not searchable"));
    const SearchResponse malformed = runSearch(engine, "beta AND");
    EXPECT_EQ(malformed.total, 0u);
    EXPECT_FALSE(malformed.warnings.empty());
  }
  {
    SearchEngine reopened(path_.string(), searchOptions());
    EXPECT_EQ(reopened.documentCount(), 1u);
    const SearchResponse beta = runSearch(reopened, "beta");
    ASSERT_EQ(beta.total, 1u);
    ASSERT_EQ(beta.hits.size(), 1u);
    EXPECT_EQ(beta.hits[0].id, "d1");
    EXPECT_EQ(runSearch(reopened, "alpha").total, 0u);
  }
}

TEST_F(SearchEngineTest, RejectsInvalidDocuments) {
  SearchEngine engine(path_.string(), searchOptions());

  EXPECT_THROW(engine.putDocument(Value(42)), std::invalid_argument);
  EXPECT_THROW(engine.putDocument(Value::object({{"title", "no id"}})),
               std::invalid_argument);
  EXPECT_THROW(engine.putDocument(Value::object({{"id", 7}})),
               std::invalid_argument);
  EXPECT_THROW(engine.putDocument(Value::object({{"id", ""}})),
               std::invalid_argument);
  EXPECT_THROW(engine.putDocument(Value::object({{"id", "x"}, {"body", 5}})),
               std::invalid_argument);
  EXPECT_THROW(engine.putDocument(Value::object(
                   {{"id", "x"}, {"body", "ok"}, {"tags", "not-array"}})),
               std::invalid_argument);
  EXPECT_THROW(engine.putDocument(Value::object(
                   {{"id", "x"}, {"body", "ok"}, {"tags", Value::array({5})}})),
               std::invalid_argument);
  EXPECT_EQ(engine.documentCount(), 0u);
}

TEST_F(SearchEngineTest, RejectsInvalidOptions) {
  {
    SearchOptions options = searchOptions();
    options.primaryKey = "missing";
    EXPECT_THROW(SearchEngine(path_.string(), std::move(options)),
                 std::invalid_argument);
  }
  {
    SearchOptions options = searchOptions();
    options.primaryKey = "year";
    EXPECT_THROW(SearchEngine(path_.string(), std::move(options)),
                 std::invalid_argument);
  }
  {
    SearchOptions options = searchOptions();
    options.primaryKey = "tags";
    EXPECT_THROW(SearchEngine(path_.string(), std::move(options)),
                 std::invalid_argument);
  }
  {
    SearchOptions options = searchOptions();
    options.fields = {fieldOptions("missing")};
    EXPECT_THROW(SearchEngine(path_.string(), std::move(options)),
                 std::invalid_argument);
  }
  {
    SearchOptions options = searchOptions();
    options.fields = {fieldOptions("year")};
    EXPECT_THROW(SearchEngine(path_.string(), std::move(options)),
                 std::invalid_argument);
  }
  {
    SearchOptions options = searchOptions();
    options.fields = {fieldOptions("body"), fieldOptions("body")};
    EXPECT_THROW(SearchEngine(path_.string(), std::move(options)),
                 std::invalid_argument);
  }
  {
    SearchOptions options = searchOptions();
    options.fields = {fieldOptions("body", AnalyzerType::Standard, 0.0)};
    EXPECT_THROW(SearchEngine(path_.string(), std::move(options)),
                 std::invalid_argument);
  }
  {
    SearchOptions options = searchOptions();
    options.fields = {fieldOptions(
        "body", AnalyzerType::Standard,
        std::numeric_limits<double>::quiet_NaN())};
    EXPECT_THROW(SearchEngine(path_.string(), std::move(options)),
                 std::invalid_argument);
  }
  {
    SearchOptions options = searchOptions();
    options.k1 = -1.0;
    EXPECT_THROW(SearchEngine(path_.string(), std::move(options)),
                 std::invalid_argument);
  }
  {
    SearchOptions options = searchOptions();
    options.b = 1.5;
    EXPECT_THROW(SearchEngine(path_.string(), std::move(options)),
                 std::invalid_argument);
  }
  {
    SearchOptions options = searchOptions();
    options.phraseBoost = -1.0;
    EXPECT_THROW(SearchEngine(path_.string(), std::move(options)),
                 std::invalid_argument);
  }
  {
    SearchOptions options = searchOptions();
    options.maxPrefixTerms = 0;
    EXPECT_THROW(SearchEngine(path_.string(), std::move(options)),
                 std::invalid_argument);
  }
}

}  // namespace
}  // namespace search
}  // namespace moko
