#pragma once

#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace moko {
namespace search {

enum class QueryNodeType {
  MatchAll,
  MatchNone,
  Term,
  Phrase,
  And,
  Or,
  Not,
};

/// A parsed query node.
///
/// `field` is empty for the default searchable fields. `prefix` is only set
/// on `Term` nodes. `And` and `Or` nodes may have more than two children.
struct QueryNode {
  QueryNodeType type{QueryNodeType::MatchNone};
  std::string text;
  std::string field;
  bool prefix{false};
  std::vector<std::unique_ptr<QueryNode>> children;
};

/// Result of parsing a query string.
///
/// Syntax errors are reported in `warnings`; parsing is best effort and never
/// throws for malformed query text. An empty query parses to `MatchAll`.
struct ParsedQuery {
  std::unique_ptr<QueryNode> root;
  std::vector<std::string> warnings;
  std::string defaultOperator{"or"};
};

/// Parses a query string.
///
/// Grammar summary:
/// - bare terms, quoted phrases, and trailing-`*` prefix terms;
/// - `field:term`, `field:"phrase"`, `field:(group)` and `field:*`;
/// - `AND`, `OR`, `NOT` (case-insensitive), unary `-` (equivalent to NOT),
///   and parentheses; `AND` binds tighter than `OR`;
/// - adjacent operands use `defaultOperator` ("or" or "and"). An implicit
///   adjacency before `NOT`/`-` is treated as AND, so `a -b` means
///   `a AND NOT b`;
/// - `*` alone matches all documents; `field:*` is a field-existence query.
///
/// Field names are recognized by the `name:` syntax (ASCII identifier
/// characters plus `.` and `-`); the executor validates fields against the
/// search schema.
///
/// Throws std::invalid_argument when `defaultOperator` is not "or"/"and".
ParsedQuery parseQuery(std::string_view query,
                       std::string_view defaultOperator = "or");

}  // namespace search
}  // namespace moko
