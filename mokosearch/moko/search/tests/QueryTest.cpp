#include "moko/search/Query.h"

#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include <gtest/gtest.h>

namespace moko {
namespace search {
namespace {

const QueryNode& rootOf(const ParsedQuery& parsed) {
  EXPECT_NE(parsed.root, nullptr);
  return *parsed.root;
}

void expectTerm(const QueryNode& node, std::string_view text,
                std::string_view field = {}, bool prefix = false) {
  EXPECT_EQ(node.type, QueryNodeType::Term);
  EXPECT_EQ(node.text, text);
  EXPECT_EQ(node.field, field);
  EXPECT_EQ(node.prefix, prefix);
  EXPECT_TRUE(node.children.empty());
}

void expectSingleTerm(std::string_view query, std::string_view text,
                      std::string_view field = {}, bool prefix = false,
                      std::string_view defaultOperator = "or") {
  const ParsedQuery parsed = parseQuery(query, defaultOperator);
  ASSERT_NE(parsed.root, nullptr);
  expectTerm(*parsed.root, text, field, prefix);
}

void expectRootType(std::string_view query, QueryNodeType type,
                    std::string_view defaultOperator = "or") {
  const ParsedQuery parsed = parseQuery(query, defaultOperator);
  ASSERT_NE(parsed.root, nullptr);
  EXPECT_EQ(parsed.root->type, type);
}

TEST(QueryTest, EmptyAndMatchAll) {
  {
    const ParsedQuery parsed = parseQuery("");
    EXPECT_EQ(rootOf(parsed).type, QueryNodeType::MatchAll);
    EXPECT_TRUE(parsed.warnings.empty());
  }
  expectRootType("   \t\n", QueryNodeType::MatchAll);
  {
    const ParsedQuery parsed = parseQuery("*");
    EXPECT_EQ(rootOf(parsed).type, QueryNodeType::MatchAll);
    EXPECT_TRUE(rootOf(parsed).field.empty());
  }
  {
    const ParsedQuery parsed = parseQuery("title:*");
    EXPECT_EQ(rootOf(parsed).type, QueryNodeType::MatchAll);
    EXPECT_EQ(rootOf(parsed).field, "title");
  }
  expectRootType("(*)", QueryNodeType::MatchAll);
}

TEST(QueryTest, TermsFieldsPhrasesAndPrefixes) {
  expectSingleTerm("hello", "hello");
  expectSingleTerm("title:hello", "hello", "title");
  expectSingleTerm("app*", "app", "", true);
  expectSingleTerm("title:pre*", "pre", "title", true);
  expectSingleTerm("AND*", "AND", "", true);
  expectSingleTerm("foo-bar", "foo-bar");
  expectSingleTerm("my-field:value", "value", "my-field");
  expectSingleTerm("title:body:x", "x", "body");

  {
    const ParsedQuery parsed = parseQuery("body:\"quick brown\"");
    const QueryNode& phrase = rootOf(parsed);
    EXPECT_EQ(phrase.type, QueryNodeType::Phrase);
    EXPECT_EQ(phrase.text, "quick brown");
    EXPECT_EQ(phrase.field, "body");
  }
  {
    const ParsedQuery parsed = parseQuery("\"say \\\"hi\\\"\"");
    const QueryNode& escaped = rootOf(parsed);
    EXPECT_EQ(escaped.type, QueryNodeType::Phrase);
    EXPECT_EQ(escaped.text, "say \"hi\"");
  }
  {
    const ParsedQuery parsed = parseQuery("title:(a OR b)");
    ASSERT_NE(parsed.root, nullptr);
    ASSERT_EQ(parsed.root->type, QueryNodeType::Or);
    ASSERT_EQ(parsed.root->children.size(), 2u);
    expectTerm(*parsed.root->children[0], "a", "title");
    expectTerm(*parsed.root->children[1], "b", "title");
  }
  {
    const ParsedQuery parsed = parseQuery("title:(a OR body:b)");
    ASSERT_NE(parsed.root, nullptr);
    ASSERT_EQ(parsed.root->type, QueryNodeType::Or);
    ASSERT_EQ(parsed.root->children.size(), 2u);
    expectTerm(*parsed.root->children[0], "a", "title");
    expectTerm(*parsed.root->children[1], "b", "body");
  }
}

TEST(QueryTest, BooleanPrecedenceAndDefaultOperator) {
  {
    const ParsedQuery parsed = parseQuery("a OR b AND c");
    ASSERT_NE(parsed.root, nullptr);
    ASSERT_EQ(parsed.root->type, QueryNodeType::Or);
    ASSERT_EQ(parsed.root->children.size(), 2u);
    expectTerm(*parsed.root->children[0], "a");
    const QueryNode& andNode = *parsed.root->children[1];
    ASSERT_EQ(andNode.type, QueryNodeType::And);
    ASSERT_EQ(andNode.children.size(), 2u);
    expectTerm(*andNode.children[0], "b");
    expectTerm(*andNode.children[1], "c");
  }
  {
    const ParsedQuery parsed = parseQuery("a AND b OR c");
    ASSERT_NE(parsed.root, nullptr);
    ASSERT_EQ(parsed.root->type, QueryNodeType::Or);
    ASSERT_EQ(parsed.root->children.size(), 2u);
    const QueryNode& leftAnd = *parsed.root->children[0];
    ASSERT_EQ(leftAnd.type, QueryNodeType::And);
    ASSERT_EQ(leftAnd.children.size(), 2u);
    expectTerm(*leftAnd.children[0], "a");
    expectTerm(*leftAnd.children[1], "b");
    expectTerm(*parsed.root->children[1], "c");
  }
  {
    const ParsedQuery parsed = parseQuery("(a OR b) AND c");
    ASSERT_NE(parsed.root, nullptr);
    ASSERT_EQ(parsed.root->type, QueryNodeType::And);
    ASSERT_EQ(parsed.root->children.size(), 2u);
    ASSERT_EQ(parsed.root->children[0]->type, QueryNodeType::Or);
    expectTerm(*parsed.root->children[1], "c");
  }
  {
    const ParsedQuery parsed = parseQuery("a b c");
    ASSERT_NE(parsed.root, nullptr);
    ASSERT_EQ(parsed.root->type, QueryNodeType::Or);
    EXPECT_EQ(parsed.root->children.size(), 3u);
  }
  {
    const ParsedQuery parsed = parseQuery("a b c", "and");
    ASSERT_NE(parsed.root, nullptr);
    ASSERT_EQ(parsed.root->type, QueryNodeType::And);
    EXPECT_EQ(parsed.root->children.size(), 3u);
  }
  {
    const ParsedQuery parsed = parseQuery("a b", "AND");
    ASSERT_NE(parsed.root, nullptr);
    EXPECT_EQ(parsed.root->type, QueryNodeType::And);
    EXPECT_EQ(parsed.defaultOperator, "and");
  }
  EXPECT_THROW(parseQuery("a", "xor"), std::invalid_argument);
}

TEST(QueryTest, NegationSemantics) {
  {
    const ParsedQuery parsed = parseQuery("a -b");
    ASSERT_NE(parsed.root, nullptr);
    ASSERT_EQ(parsed.root->type, QueryNodeType::And);
    ASSERT_EQ(parsed.root->children.size(), 2u);
    expectTerm(*parsed.root->children[0], "a");
    ASSERT_EQ(parsed.root->children[1]->type, QueryNodeType::Not);
    ASSERT_EQ(parsed.root->children[1]->children.size(), 1u);
    expectTerm(*parsed.root->children[1]->children[0], "b");
  }
  {
    const ParsedQuery parsed = parseQuery("a OR -b");
    ASSERT_NE(parsed.root, nullptr);
    ASSERT_EQ(parsed.root->type, QueryNodeType::Or);
    EXPECT_EQ(parsed.root->children[0]->type, QueryNodeType::Term);
    EXPECT_EQ(parsed.root->children[1]->type, QueryNodeType::Not);
  }
  {
    const ParsedQuery parsed = parseQuery("a AND NOT b");
    ASSERT_NE(parsed.root, nullptr);
    ASSERT_EQ(parsed.root->type, QueryNodeType::And);
    EXPECT_EQ(parsed.root->children[1]->type, QueryNodeType::Not);
  }
  {
    const ParsedQuery parsed = parseQuery("NOT a OR b");
    ASSERT_NE(parsed.root, nullptr);
    ASSERT_EQ(parsed.root->type, QueryNodeType::Or);
    EXPECT_EQ(parsed.root->children[0]->type, QueryNodeType::Not);
  }
  {
    const ParsedQuery parsed = parseQuery("NOT (a OR b)");
    ASSERT_NE(parsed.root, nullptr);
    ASSERT_EQ(parsed.root->type, QueryNodeType::Not);
    ASSERT_EQ(parsed.root->children.size(), 1u);
    EXPECT_EQ(parsed.root->children[0]->type, QueryNodeType::Or);
  }
  {
    const ParsedQuery parsed = parseQuery("--a");
    ASSERT_NE(parsed.root, nullptr);
    ASSERT_EQ(parsed.root->type, QueryNodeType::Not);
    EXPECT_EQ(parsed.root->children[0]->type, QueryNodeType::Not);
  }
  {
    // Implicit adjacency before negation is AND, even with default OR.
    const ParsedQuery parsed = parseQuery("a b -c");
    ASSERT_NE(parsed.root, nullptr);
    ASSERT_EQ(parsed.root->type, QueryNodeType::Or);
    ASSERT_EQ(parsed.root->children.size(), 2u);
    expectTerm(*parsed.root->children[0], "a");
    ASSERT_EQ(parsed.root->children[1]->type, QueryNodeType::And);
    EXPECT_EQ(parsed.root->children[1]->children[1]->type,
              QueryNodeType::Not);
  }
}

TEST(QueryTest, FieldScopePropagatesThroughGroupsAndNot) {
  {
    const ParsedQuery parsed = parseQuery("title:(a -b)");
    ASSERT_NE(parsed.root, nullptr);
    ASSERT_EQ(parsed.root->type, QueryNodeType::And);
    expectTerm(*parsed.root->children[0], "a", "title");
    const QueryNode& notNode = *parsed.root->children[1];
    ASSERT_EQ(notNode.type, QueryNodeType::Not);
    expectTerm(*notNode.children[0], "b", "title");
  }
  {
    const ParsedQuery parsed = parseQuery("title:NOT a");
    ASSERT_NE(parsed.root, nullptr);
    ASSERT_EQ(parsed.root->type, QueryNodeType::Not);
    expectTerm(*parsed.root->children[0], "a", "title");
  }
}

TEST(QueryTest, MalformedQueriesProduceWarnings) {
  {
    const ParsedQuery parsed = parseQuery("a AND");
    EXPECT_FALSE(parsed.warnings.empty());
    EXPECT_EQ(rootOf(parsed).type, QueryNodeType::MatchNone);
  }
  {
    const ParsedQuery parsed = parseQuery("title:");
    EXPECT_FALSE(parsed.warnings.empty());
    EXPECT_EQ(rootOf(parsed).type, QueryNodeType::MatchNone);
  }
  {
    const ParsedQuery parsed = parseQuery("(a");
    EXPECT_FALSE(parsed.warnings.empty());
    expectTerm(rootOf(parsed), "a");
  }
  {
    const ParsedQuery parsed = parseQuery("a )");
    EXPECT_FALSE(parsed.warnings.empty());
    expectTerm(rootOf(parsed), "a");
  }
  {
    const ParsedQuery parsed = parseQuery(")");
    EXPECT_FALSE(parsed.warnings.empty());
    EXPECT_EQ(rootOf(parsed).type, QueryNodeType::MatchNone);
  }
  {
    const ParsedQuery parsed = parseQuery("()");
    EXPECT_FALSE(parsed.warnings.empty());
    EXPECT_EQ(rootOf(parsed).type, QueryNodeType::MatchNone);
  }
  {
    const ParsedQuery parsed = parseQuery("a OR");
    EXPECT_FALSE(parsed.warnings.empty());
    EXPECT_EQ(rootOf(parsed).type, QueryNodeType::MatchNone);
  }
  {
    const ParsedQuery parsed = parseQuery("\"unterminated");
    EXPECT_FALSE(parsed.warnings.empty());
    ASSERT_EQ(rootOf(parsed).type, QueryNodeType::Phrase);
    EXPECT_EQ(rootOf(parsed).text, "unterminated");
  }
}

}  // namespace
}  // namespace search
}  // namespace moko
