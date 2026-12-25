#include "moko/search/Query.h"

#include <cstddef>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace moko {
namespace search {
namespace {

bool isAsciiSpace(char c) {
  return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' ||
         c == '\v';
}

bool isAsciiAlpha(char c) {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

bool isAsciiDigit(char c) { return c >= '0' && c <= '9'; }

bool isFieldNameStart(char c) { return isAsciiAlpha(c) || c == '_'; }

bool isFieldNameChar(char c) {
  return isAsciiAlpha(c) || isAsciiDigit(c) || c == '_' || c == '.' ||
         c == '-';
}

std::string lowerAscii(std::string_view text) {
  std::string result;
  result.reserve(text.size());
  for (char c : text) {
    if (c >= 'A' && c <= 'Z') {
      c = static_cast<char>(c - 'A' + 'a');
    }
    result.push_back(c);
  }
  return result;
}

enum class TokenKind {
  Term,
  Phrase,
  And,
  Or,
  Not,
  Field,
  LParen,
  RParen,
  All,
  End,
};

struct Token {
  TokenKind kind{TokenKind::End};
  std::string text;
  bool prefix{false};
};

Token makeToken(TokenKind kind) {
  Token token;
  token.kind = kind;
  return token;
}

Token makeToken(TokenKind kind, std::string text) {
  Token token;
  token.kind = kind;
  token.text = std::move(text);
  return token;
}

class Lexer {
 public:
  Lexer(std::string_view input, std::vector<std::string>* warnings)
      : input_(input), warnings_(warnings) {}

  std::vector<Token> lex() {
    std::vector<Token> tokens;
    size_t pos = 0;
    while (pos < input_.size()) {
      if (isAsciiSpace(input_[pos])) {
        ++pos;
        continue;
      }
      const char c = input_[pos];
      if (c == '(') {
        tokens.push_back(makeToken(TokenKind::LParen));
        ++pos;
        continue;
      }
      if (c == ')') {
        tokens.push_back(makeToken(TokenKind::RParen));
        ++pos;
        continue;
      }
      if (c == '"') {
        tokens.push_back(lexPhrase(pos));
        continue;
      }
      if (c == '-' && pos + 1 < input_.size() &&
          !isAsciiSpace(input_[pos + 1]) && input_[pos + 1] != ')') {
        tokens.push_back(makeToken(TokenKind::Not));
        ++pos;
        continue;
      }
      if (isFieldNameStart(c)) {
        size_t end = pos + 1;
        while (end < input_.size() && isFieldNameChar(input_[end])) {
          ++end;
        }
        if (end < input_.size() && input_[end] == ':') {
          tokens.push_back(
              makeToken(TokenKind::Field, std::string(input_.substr(
                                              pos, end - pos))));
          pos = end + 1;
          continue;
        }
      }
      tokens.push_back(lexWord(pos));
    }
    tokens.push_back(makeToken(TokenKind::End));
    return tokens;
  }

 private:
  Token lexPhrase(size_t& pos) {
    ++pos;  // Opening quote.
    std::string value;
    bool closed = false;
    while (pos < input_.size()) {
      const char c = input_[pos];
      if (c == '\\' && pos + 1 < input_.size()) {
        value.push_back(input_[pos + 1]);
        pos += 2;
        continue;
      }
      if (c == '"') {
        ++pos;
        closed = true;
        break;
      }
      value.push_back(c);
      ++pos;
    }
    if (!closed && warnings_ != nullptr) {
      warnings_->push_back("unterminated phrase");
    }
    return makeToken(TokenKind::Phrase, std::move(value));
  }

  Token lexWord(size_t& pos) {
    const size_t start = pos;
    while (pos < input_.size()) {
      const char c = input_[pos];
      if (isAsciiSpace(c) || c == '(' || c == ')' || c == '"') {
        break;
      }
      ++pos;
    }
    std::string raw(input_.substr(start, pos - start));
    if (raw.empty()) {
      // Defensive: a character that was not handled above must still
      // consume input, otherwise the lexer could loop forever.
      ++pos;
      return makeToken(TokenKind::Term);
    }

    const std::string lower = lowerAscii(raw);
    if (lower == "and") {
      return makeToken(TokenKind::And);
    }
    if (lower == "or") {
      return makeToken(TokenKind::Or);
    }
    if (lower == "not") {
      return makeToken(TokenKind::Not);
    }

    size_t end = raw.size();
    while (end > 0 && raw[end - 1] == '*') {
      --end;
    }
    const bool hadStar = end != raw.size();
    raw.resize(end);
    if (raw.empty()) {
      if (hadStar) {
        return makeToken(TokenKind::All);
      }
      return makeToken(TokenKind::Term);
    }
    if (hadStar) {
      Token token = makeToken(TokenKind::Term, std::move(raw));
      token.prefix = true;
      return token;
    }
    return makeToken(TokenKind::Term, std::move(raw));
  }

  std::string_view input_;
  std::vector<std::string>* warnings_;
};

std::unique_ptr<QueryNode> makeNode(QueryNodeType type) {
  auto node = std::make_unique<QueryNode>();
  node->type = type;
  return node;
}

std::unique_ptr<QueryNode> makeBinary(QueryNodeType type,
                                      std::unique_ptr<QueryNode> left,
                                      std::unique_ptr<QueryNode> right) {
  auto node = makeNode(type);
  auto append = [&](std::unique_ptr<QueryNode> child) {
    if (!child) {
      return;
    }
    if (child->type == type) {
      for (auto& grandChild : child->children) {
        node->children.push_back(std::move(grandChild));
      }
      return;
    }
    node->children.push_back(std::move(child));
  };
  append(std::move(left));
  append(std::move(right));
  return node;
}

void applyField(QueryNode* node, const std::string& field) {
  if (node == nullptr) {
    return;
  }
  switch (node->type) {
    case QueryNodeType::Term:
    case QueryNodeType::Phrase:
    case QueryNodeType::MatchAll:
    case QueryNodeType::MatchNone:
      if (node->field.empty()) {
        node->field = field;
      }
      return;
    case QueryNodeType::And:
    case QueryNodeType::Or:
    case QueryNodeType::Not:
      for (auto& child : node->children) {
        applyField(child.get(), field);
      }
      return;
  }
}

bool canStartOperand(TokenKind kind) {
  switch (kind) {
    case TokenKind::Term:
    case TokenKind::Phrase:
    case TokenKind::All:
    case TokenKind::LParen:
    case TokenKind::Field:
    case TokenKind::Not:
      return true;
    default:
      return false;
  }
}

class Parser {
 public:
  Parser(std::vector<Token> tokens, std::string defaultOperator,
         std::vector<std::string>* warnings)
      : tokens_(std::move(tokens)),
        defaultOperator_(std::move(defaultOperator)),
        warnings_(warnings) {}

  std::unique_ptr<QueryNode> parse() {
    if (peek().kind == TokenKind::End) {
      return makeNode(QueryNodeType::MatchAll);
    }
    auto root = parseExpression(0);
    if (peek().kind != TokenKind::End) {
      warn("unexpected token '" + peek().text + "'");
      while (peek().kind != TokenKind::End) {
        advance();
      }
    }
    if (!root) {
      return makeNode(QueryNodeType::MatchNone);
    }
    return root;
  }

 private:
  const Token& peek() const { return tokens_[pos_]; }

  Token advance() {
    Token token = tokens_[pos_];
    if (pos_ + 1 < tokens_.size()) {
      ++pos_;
    }
    return token;
  }

  void warn(const std::string& message) {
    if (warnings_ != nullptr) {
      warnings_->push_back(message);
    }
  }

  std::unique_ptr<QueryNode> parseExpression(int minPrecedence) {
    auto left = parseUnary();
    if (!left) {
      return nullptr;
    }
    while (true) {
      const TokenKind kind = peek().kind;
      bool isAnd = false;
      bool explicitOperator = false;
      int precedence = 0;
      if (kind == TokenKind::And) {
        isAnd = true;
        explicitOperator = true;
        precedence = 2;
      } else if (kind == TokenKind::Or) {
        isAnd = false;
        explicitOperator = true;
        precedence = 1;
      } else if (kind == TokenKind::Not) {
        // Adjacent negation is exclusion, independent of the default
        // operator: "a -b" means "a AND NOT b".
        isAnd = true;
        precedence = 2;
      } else if (canStartOperand(kind)) {
        isAnd = defaultOperator_ == "and";
        precedence = isAnd ? 2 : 1;
      } else {
        break;
      }
      if (precedence < minPrecedence) {
        break;
      }
      if (explicitOperator) {
        advance();
      }
      auto right = parseExpression(precedence + 1);
      if (!right) {
        return nullptr;
      }
      left = makeBinary(isAnd ? QueryNodeType::And : QueryNodeType::Or,
                        std::move(left), std::move(right));
    }
    return left;
  }

  std::unique_ptr<QueryNode> parseUnary() {
    if (peek().kind == TokenKind::Not) {
      advance();
      auto child = parseUnary();
      if (!child) {
        warn("NOT requires an operand");
        return nullptr;
      }
      auto node = makeNode(QueryNodeType::Not);
      node->children.push_back(std::move(child));
      return node;
    }
    if (peek().kind == TokenKind::Field) {
      const std::string field = advance().text;
      auto child = parseUnary();
      if (!child) {
        warn("field '" + field + "' requires an operand");
        return nullptr;
      }
      applyField(child.get(), field);
      return child;
    }
    return parsePrimary();
  }

  std::unique_ptr<QueryNode> parsePrimary() {
    switch (peek().kind) {
      case TokenKind::LParen: {
        advance();
        auto node = parseExpression(0);
        if (peek().kind == TokenKind::RParen) {
          advance();
        } else {
          warn("missing ')'");
        }
        return node;
      }
      case TokenKind::Term: {
        Token token = advance();
        auto node = makeNode(QueryNodeType::Term);
        node->text = std::move(token.text);
        node->prefix = token.prefix;
        return node;
      }
      case TokenKind::Phrase: {
        Token token = advance();
        auto node = makeNode(QueryNodeType::Phrase);
        node->text = std::move(token.text);
        return node;
      }
      case TokenKind::All:
        advance();
        return makeNode(QueryNodeType::MatchAll);
      case TokenKind::End:
      case TokenKind::RParen:
        warn("missing query operand");
        return nullptr;
      case TokenKind::And:
      case TokenKind::Or: {
        warn("unexpected operator '" + peek().text + "'");
        advance();
        return nullptr;
      }
      case TokenKind::Not:
      case TokenKind::Field:
        // Handled by parseUnary; unreachable here.
        advance();
        return nullptr;
    }
    return nullptr;
  }

  std::vector<Token> tokens_;
  size_t pos_{0};
  std::string defaultOperator_;
  std::vector<std::string>* warnings_;
};

}  // namespace

ParsedQuery parseQuery(std::string_view query,
                       std::string_view defaultOperator) {
  std::string normalized = lowerAscii(defaultOperator);
  if (normalized != "or" && normalized != "and") {
    throw std::invalid_argument(
        "moko: defaultOperator must be 'or' or 'and'");
  }

  ParsedQuery result;
  result.defaultOperator = normalized;
  Lexer lexer(query, &result.warnings);
  std::vector<Token> tokens = lexer.lex();
  Parser parser(std::move(tokens), normalized, &result.warnings);
  result.root = parser.parse();
  return result;
}

}  // namespace search
}  // namespace moko
