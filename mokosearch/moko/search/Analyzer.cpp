#include "moko/search/Analyzer.h"

#include <stdexcept>
#include <string>
#include <unordered_set>
#include <utility>

namespace moko {
namespace search {
namespace {

struct Utf8Char {
  char32_t codePoint{0};
  size_t next{0};
  bool valid{false};
};

Utf8Char decodeUtf8(std::string_view text, size_t pos) {
  const auto byteAt = [&](size_t index) {
    return static_cast<unsigned char>(text[index]);
  };
  const unsigned char lead = byteAt(pos);
  if (lead < 0x80) {
    return Utf8Char{lead, pos + 1, true};
  }

  size_t length = 0;
  char32_t codePoint = 0;
  char32_t minimum = 0;
  if (lead >= 0xC2 && lead <= 0xDF) {
    length = 2;
    codePoint = lead & 0x1F;
    minimum = 0x80;
  } else if (lead >= 0xE0 && lead <= 0xEF) {
    length = 3;
    codePoint = lead & 0x0F;
    minimum = 0x800;
  } else if (lead >= 0xF0 && lead <= 0xF4) {
    length = 4;
    codePoint = lead & 0x07;
    minimum = 0x10000;
  } else {
    return Utf8Char{0, pos + 1, false};
  }
  if (pos + length > text.size()) {
    return Utf8Char{0, pos + 1, false};
  }
  for (size_t i = 1; i < length; ++i) {
    const unsigned char continuation = byteAt(pos + i);
    if ((continuation & 0xC0) != 0x80) {
      return Utf8Char{0, pos + 1, false};
    }
    codePoint = (codePoint << 6) | (continuation & 0x3F);
  }
  if (codePoint < minimum || codePoint > 0x10FFFF ||
      (codePoint >= 0xD800 && codePoint <= 0xDFFF)) {
    return Utf8Char{0, pos + 1, false};
  }
  return Utf8Char{codePoint, pos + length, true};
}

bool isCjk(char32_t codePoint) {
  return (codePoint >= 0x3400 && codePoint <= 0x4DBF) ||
         (codePoint >= 0x4E00 && codePoint <= 0x9FFF) ||
         (codePoint >= 0xF900 && codePoint <= 0xFAFF) ||
         (codePoint >= 0x20000 && codePoint <= 0x2FA1F);
}

bool isAsciiAlnum(char32_t codePoint) {
  return (codePoint >= 'a' && codePoint <= 'z') ||
         (codePoint >= 'A' && codePoint <= 'Z') ||
         (codePoint >= '0' && codePoint <= '9');
}

char toLowerAscii(char c) {
  if (c >= 'A' && c <= 'Z') {
    return static_cast<char>(c - 'A' + 'a');
  }
  return c;
}

const std::unordered_set<std::string>& englishStopWords() {
  static const std::unordered_set<std::string> words = {
      "a",    "an",   "and",  "are", "as",   "at",   "be",   "by",
      "for",  "from", "has",  "he",  "in",   "is",   "it",   "its",
      "of",   "on",   "or",   "that", "the",  "this", "to",   "was",
      "were", "will", "with",
  };
  return words;
}

bool endsWith(std::string_view text, std::string_view suffix) {
  return text.size() >= suffix.size() &&
         text.compare(text.size() - suffix.size(), suffix.size(), suffix) ==
             0;
}

std::string stemEnglish(std::string word) {
  if (word.size() > 4 && endsWith(word, "ies")) {
    word.resize(word.size() - 3);
    word.push_back('y');
    return word;
  }
  if (word.size() > 2 && word.back() == 's' && !endsWith(word, "ss")) {
    word.pop_back();
  }
  return word;
}

}  // namespace

const char* analyzerName(AnalyzerType type) {
  switch (type) {
    case AnalyzerType::Standard:
      return "standard";
    case AnalyzerType::CjkBigram:
      return "cjk-bigram";
    case AnalyzerType::English:
      return "english";
  }
  return "standard";
}

AnalyzerType parseAnalyzer(std::string_view name) {
  std::string lower;
  lower.reserve(name.size());
  for (char c : name) {
    lower.push_back(toLowerAscii(c));
  }
  if (lower == "standard") {
    return AnalyzerType::Standard;
  }
  if (lower == "cjk-bigram" || lower == "cjk_bigram") {
    return AnalyzerType::CjkBigram;
  }
  if (lower == "english") {
    return AnalyzerType::English;
  }
  throw std::invalid_argument("moko: unknown analyzer '" +
                              std::string(name) + "'");
}

std::vector<Token> analyze(std::string_view text, AnalyzerType type) {
  std::vector<Token> tokens;

  auto emit = [&](std::string term, size_t start, size_t end) {
    if (term.empty()) {
      return;
    }
    Token token;
    token.term = std::move(term);
    token.position = static_cast<uint32_t>(tokens.size());
    token.start = start;
    token.end = end;
    tokens.push_back(std::move(token));
  };

  std::string latin;
  size_t latinStart = 0;
  size_t latinEnd = 0;
  auto flushLatin = [&] {
    if (latin.empty()) {
      return;
    }
    const size_t start = latinStart;
    const size_t end = latinEnd;
    std::string term = std::move(latin);
    latin.clear();
    if (type == AnalyzerType::English) {
      if (englishStopWords().count(term) != 0) {
        return;
      }
      term = stemEnglish(std::move(term));
    }
    emit(std::move(term), start, end);
  };

  // Only CjkBigram keeps a pending CJK code point: a bigram needs the next
  // code point, and a run of length one is emitted when the run ends.
  bool havePendingCjk = false;
  size_t cjkRunLength = 0;
  std::string pendingCjk;
  size_t pendingStart = 0;
  auto flushCjkRun = [&] {
    if (type == AnalyzerType::CjkBigram && havePendingCjk &&
        cjkRunLength == 1) {
      emit(std::move(pendingCjk), pendingStart,
           pendingStart + pendingCjk.size());
    }
    pendingCjk.clear();
    havePendingCjk = false;
    cjkRunLength = 0;
  };

  size_t pos = 0;
  while (pos < text.size()) {
    const Utf8Char decoded = decodeUtf8(text, pos);
    if (!decoded.valid) {
      flushLatin();
      flushCjkRun();
      pos = decoded.next;
      continue;
    }

    if (isAsciiAlnum(decoded.codePoint)) {
      flushCjkRun();
      if (latin.empty()) {
        latinStart = pos;
      }
      latinEnd = decoded.next;
      latin.push_back(toLowerAscii(static_cast<char>(decoded.codePoint)));
    } else if (isCjk(decoded.codePoint) &&
               type != AnalyzerType::English) {
      flushLatin();
      if (type == AnalyzerType::Standard) {
        emit(std::string(text.substr(pos, decoded.next - pos)), pos,
             decoded.next);
      } else {
        const std::string current(text.substr(pos, decoded.next - pos));
        if (havePendingCjk) {
          emit(pendingCjk + current, pendingStart, decoded.next);
          pendingCjk = current;
          pendingStart = pos;
          ++cjkRunLength;
        } else {
          pendingCjk = current;
          pendingStart = pos;
          havePendingCjk = true;
          cjkRunLength = 1;
        }
      }
    } else {
      flushLatin();
      flushCjkRun();
    }
    pos = decoded.next;
  }
  flushLatin();
  flushCjkRun();
  return tokens;
}

}  // namespace search
}  // namespace moko
