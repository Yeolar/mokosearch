#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace moko {
namespace search {

/// Text analysis mode used at both indexing and query time.
///
/// - Standard: lowercase ASCII alphanumeric words plus one token per CJK
///   code point.
/// - CjkBigram: lowercase ASCII alphanumeric words plus overlapping CJK
///   bigrams. A CJK run of length one contributes a single-character token.
/// - English: lowercase ASCII alphanumeric words, English stop words removed,
///   and simple plural normalization (`stories` -> `story`, `docs` -> `doc`).
///   CJK code points are not indexed.
enum class AnalyzerType {
  Standard,
  CjkBigram,
  English,
};

/// Stable display/config name: "standard", "cjk-bigram" or "english".
const char* analyzerName(AnalyzerType type);

/// Parses "standard", "cjk-bigram" (also "cjk_bigram") or "english"
/// case-insensitively. Throws std::invalid_argument for unknown names.
AnalyzerType parseAnalyzer(std::string_view name);

/// One analyzed token. `position` is the token ordinal inside the analyzed
/// text (zero-based, consecutive over emitted tokens). `start` and `end` are
/// byte offsets into the original text.
struct Token {
  std::string term;
  uint32_t position{0};
  size_t start{0};
  size_t end{0};
};

/// Analyzes UTF-8 text. Invalid UTF-8 bytes are skipped. Non-ASCII characters
/// outside the supported CJK ranges act as separators.
std::vector<Token> analyze(std::string_view text,
                           AnalyzerType type = AnalyzerType::Standard);

}  // namespace search
}  // namespace moko
