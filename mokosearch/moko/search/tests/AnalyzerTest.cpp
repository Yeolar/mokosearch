#include "moko/search/Analyzer.h"

#include <stdexcept>
#include <string>
#include <vector>

#include <gtest/gtest.h>

namespace moko {
namespace search {
namespace {

std::vector<std::string> terms(std::string_view text, AnalyzerType type) {
  std::vector<std::string> result;
  for (const Token& token : analyze(text, type)) {
    result.push_back(token.term);
  }
  return result;
}

TEST(AnalyzerTest, NamesAndParsing) {
  EXPECT_STREQ(analyzerName(AnalyzerType::Standard), "standard");
  EXPECT_STREQ(analyzerName(AnalyzerType::CjkBigram), "cjk-bigram");
  EXPECT_STREQ(analyzerName(AnalyzerType::English), "english");

  EXPECT_EQ(parseAnalyzer("standard"), AnalyzerType::Standard);
  EXPECT_EQ(parseAnalyzer("Standard"), AnalyzerType::Standard);
  EXPECT_EQ(parseAnalyzer("cjk-bigram"), AnalyzerType::CjkBigram);
  EXPECT_EQ(parseAnalyzer("CJK_BIGRAM"), AnalyzerType::CjkBigram);
  EXPECT_EQ(parseAnalyzer("english"), AnalyzerType::English);
  EXPECT_THROW(parseAnalyzer(""), std::invalid_argument);
  EXPECT_THROW(parseAnalyzer("chinese"), std::invalid_argument);
}

TEST(AnalyzerTest, StandardAnalyzer) {
  const std::vector<Token> tokens = analyze(
      "Hello, WORLD 123 中文!", AnalyzerType::Standard);
  ASSERT_EQ(tokens.size(), 5u);
  EXPECT_EQ(tokens[0].term, "hello");
  EXPECT_EQ(tokens[0].position, 0u);
  EXPECT_EQ(tokens[0].start, 0u);
  EXPECT_EQ(tokens[0].end, 5u);
  EXPECT_EQ(tokens[1].term, "world");
  EXPECT_EQ(tokens[1].position, 1u);
  EXPECT_EQ(tokens[1].start, 7u);
  EXPECT_EQ(tokens[1].end, 12u);
  EXPECT_EQ(tokens[2].term, "123");
  EXPECT_EQ(tokens[2].position, 2u);
  EXPECT_EQ(tokens[2].start, 13u);
  EXPECT_EQ(tokens[2].end, 16u);
  EXPECT_EQ(tokens[3].term, "中");
  EXPECT_EQ(tokens[3].position, 3u);
  EXPECT_EQ(tokens[3].start, 17u);
  EXPECT_EQ(tokens[3].end, 20u);
  EXPECT_EQ(tokens[4].term, "文");
  EXPECT_EQ(tokens[4].position, 4u);
  EXPECT_EQ(tokens[4].start, 20u);
  EXPECT_EQ(tokens[4].end, 23u);

  EXPECT_EQ(terms("foo-bar_baz", AnalyzerType::Standard),
            (std::vector<std::string>{"foo", "bar", "baz"}));
  EXPECT_TRUE(terms("   ", AnalyzerType::Standard).empty());
  EXPECT_TRUE(terms("", AnalyzerType::Standard).empty());
}

TEST(AnalyzerTest, CjkBigramAnalyzer) {
  const std::vector<Token> tokens = analyze("无线耳机", AnalyzerType::CjkBigram);
  ASSERT_EQ(tokens.size(), 3u);
  EXPECT_EQ(tokens[0].term, "无线");
  EXPECT_EQ(tokens[0].position, 0u);
  EXPECT_EQ(tokens[0].start, 0u);
  EXPECT_EQ(tokens[0].end, 6u);
  EXPECT_EQ(tokens[1].term, "线耳");
  EXPECT_EQ(tokens[1].position, 1u);
  EXPECT_EQ(tokens[1].start, 3u);
  EXPECT_EQ(tokens[1].end, 9u);
  EXPECT_EQ(tokens[2].term, "耳机");
  EXPECT_EQ(tokens[2].position, 2u);
  EXPECT_EQ(tokens[2].start, 6u);
  EXPECT_EQ(tokens[2].end, 12u);

  EXPECT_EQ(terms("中", AnalyzerType::CjkBigram),
            (std::vector<std::string>{"中"}));
  EXPECT_EQ(terms("5G手机", AnalyzerType::CjkBigram),
            (std::vector<std::string>{"5g", "手机"}));
  EXPECT_EQ(terms("C++ 编程", AnalyzerType::CjkBigram),
            (std::vector<std::string>{"c", "编程"}));
  EXPECT_EQ(terms("中文 English 分词", AnalyzerType::CjkBigram),
            (std::vector<std::string>{"中文", "english", "分词"}));
}

TEST(AnalyzerTest, EnglishAnalyzer) {
  const std::vector<Token> tokens = analyze(
      "The QUICK brown docs are running stories",
      AnalyzerType::English);
  std::vector<std::string> expectedTerms = {
      "quick", "brown", "doc", "running", "story"};
  ASSERT_EQ(tokens.size(), expectedTerms.size());
  for (size_t i = 0; i < tokens.size(); ++i) {
    EXPECT_EQ(tokens[i].term, expectedTerms[i]);
    EXPECT_EQ(tokens[i].position, i);
  }
  EXPECT_EQ(tokens[0].start, 4u);
  EXPECT_EQ(tokens[0].end, 9u);
  // Offsets refer to the original word even when plural normalization
  // changes the indexed term.
  EXPECT_EQ(tokens[2].start, 16u);
  EXPECT_EQ(tokens[2].end, 20u);

  EXPECT_TRUE(terms("the and of", AnalyzerType::English).empty());
  EXPECT_EQ(terms("hello 中文 world", AnalyzerType::English),
            (std::vector<std::string>{"hello", "world"}));
  EXPECT_EQ(terms("class", AnalyzerType::English),
            (std::vector<std::string>{"class"}));
}

TEST(AnalyzerTest, HandlesInvalidUtf8) {
  std::string text = "he";
  text.push_back(static_cast<char>(0xFF));
  text += "llo ";
  text.push_back(static_cast<char>(0xE4));
  text.push_back(static_cast<char>(0xB8));
  EXPECT_EQ(terms(text, AnalyzerType::Standard),
            (std::vector<std::string>{"he", "llo"}));
  EXPECT_TRUE(terms(std::string("\xFF", 1), AnalyzerType::CjkBigram).empty());
  EXPECT_TRUE(terms(std::string("\xE4\xB8", 2), AnalyzerType::Standard).empty());
}

}  // namespace
}  // namespace search
}  // namespace moko
