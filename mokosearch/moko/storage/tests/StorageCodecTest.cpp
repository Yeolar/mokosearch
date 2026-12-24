#include "moko/storage/StorageCodec.h"

#include <cstdint>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "moko/base/Varint.h"
#include "moko/record/DataType.h"
#include "moko/record/FieldMeta.h"
#include "moko/record/RecordMeta.h"

namespace moko {
namespace storage {
namespace {

std::string manualBlock(uint64_t count,
                        uint64_t firstDocId,
                        uint64_t frequency,
                        uint64_t positionCount,
                        const std::vector<uint64_t>& deltas) {
  std::string out;
  appendVarint(out, count);
  appendVarint(out, firstDocId);
  appendVarint(out, frequency);
  appendVarint(out, positionCount);
  for (const uint64_t delta : deltas) appendVarint(out, delta);
  return out;
}

TEST(StorageCodecTest, PostingBlockRoundTripAndValidation) {
  std::vector<Posting> entries;
  entries.push_back(Posting{0, 1, {0, 2, 5}});
  entries.push_back(Posting{1, 3, {}});
  entries.push_back(Posting{9, 2, {7, 7, 10}});
  const std::string payload = encodePostingBlock(0, entries);
  EXPECT_EQ(encodePostingBlock(0, entries.data(), entries.size()), payload);
  EXPECT_THROW(encodePostingBlock(0, nullptr, 0), std::invalid_argument);
  EXPECT_THROW(encodePostingBlock(0, nullptr, 1), std::invalid_argument);
  std::vector<Posting> decoded;
  decodePostingBlock(payload, 0, &decoded);
  ASSERT_EQ(decoded.size(), entries.size());
  for (size_t i = 0; i < entries.size(); ++i) {
    EXPECT_EQ(decoded[i].docId, entries[i].docId);
    EXPECT_EQ(decoded[i].frequency, entries[i].frequency);
    EXPECT_EQ(decoded[i].positions, entries[i].positions);
  }

  EXPECT_THROW(encodePostingBlock(0, {}), std::invalid_argument);
  EXPECT_THROW(encodePostingBlock(1, entries), std::invalid_argument);
  std::vector<Posting> unsortedDocs = entries;
  unsortedDocs[1].docId = 0;
  EXPECT_THROW(encodePostingBlock(0, unsortedDocs), std::invalid_argument);
  std::vector<Posting> zeroFrequency = entries;
  zeroFrequency[0].frequency = 0;
  EXPECT_THROW(encodePostingBlock(0, zeroFrequency), std::invalid_argument);
  std::vector<Posting> unsortedPositions = entries;
  unsortedPositions[0].positions = {3, 1};
  EXPECT_THROW(encodePostingBlock(0, unsortedPositions),
               std::invalid_argument);

  EXPECT_THROW(decodePostingBlock("", 0, &decoded), std::runtime_error);
  EXPECT_THROW(
      decodePostingBlock(std::string_view(payload).substr(0, payload.size() - 1),
                         0, &decoded),
      std::runtime_error);
  EXPECT_THROW(decodePostingBlock(payload + "x", 0, &decoded),
               std::runtime_error);
  EXPECT_THROW(decodePostingBlock(payload, 1, &decoded), std::runtime_error);
  EXPECT_THROW(decodePostingBlock(manualBlock(1, 2, 1, 2, {UINT32_MAX, 1}),
                                  2, &decoded),
               std::runtime_error);
  EXPECT_THROW(decodePostingBlock(manualBlock(1, 2, 1, 1, {1ULL << 32}), 2,
                                  &decoded),
               std::runtime_error);
  EXPECT_THROW(decodePostingBlock(manualBlock(1, 2, 0, 0, {}), 2, &decoded),
               std::runtime_error);
  EXPECT_THROW(decodePostingBlock(manualBlock(2, 2, 1, 0, {}), 2, &decoded),
               std::runtime_error);
  EXPECT_THROW(decodePostingBlock(manualBlock(UINT64_MAX, 0, 1, 0, {}), 0,
                                  &decoded),
               std::runtime_error);

  std::vector<Posting> tooMany;
  for (uint64_t i = 0; i <= kMaxPostingBlockEntries; ++i) {
    tooMany.push_back(Posting{i, 1, {}});
  }
  EXPECT_THROW(encodePostingBlock(0, tooMany), std::invalid_argument);
  std::string oversizedBlock;
  const uint64_t oversizedCount = kMaxPostingBlockEntries + 1;
  appendVarint(oversizedBlock, oversizedCount);
  appendVarint(oversizedBlock, 0);
  for (uint64_t i = 0; i < oversizedCount; ++i) {
    if (i > 0) appendVarint(oversizedBlock, 1);
    appendVarint(oversizedBlock, 1);
    appendVarint(oversizedBlock, 0);
  }
  EXPECT_THROW(decodePostingBlock(oversizedBlock, 0, &decoded),
               std::runtime_error);

  // A frequency without positions is valid.
  const std::string noPositions =
      encodePostingBlock(7, {Posting{7, 4, {}}});
  decodePostingBlock(noPositions, 7, &decoded);
  ASSERT_EQ(decoded.size(), 1u);
  EXPECT_EQ(decoded[0].frequency, 4u);
  EXPECT_TRUE(decoded[0].positions.empty());
}

TEST(StorageCodecTest, TermEntryRoundTripAndValidation) {
  TermEntry entry;
  entry.termId = 7;
  entry.docFreq = 2;
  entry.totalFreq = 9;
  const std::string payload = encodeTermEntry(entry);
  const TermEntry decoded = decodeTermEntry(payload);
  EXPECT_EQ(decoded.termId, 7u);
  EXPECT_EQ(decoded.docFreq, 2u);
  EXPECT_EQ(decoded.totalFreq, 9u);

  TermEntry invalidEntry = entry;
  invalidEntry.termId = 0;
  EXPECT_THROW(encodeTermEntry(invalidEntry), std::invalid_argument);
  invalidEntry = entry;
  invalidEntry.docFreq = 0;
  EXPECT_THROW(encodeTermEntry(invalidEntry), std::invalid_argument);
  invalidEntry = entry;
  invalidEntry.totalFreq = 1;
  EXPECT_THROW(encodeTermEntry(invalidEntry), std::invalid_argument);

  EXPECT_THROW(decodeTermEntry(""), std::runtime_error);
  EXPECT_THROW(decodeTermEntry(payload + "x"), std::runtime_error);
  EXPECT_THROW(
      decodeTermEntry(std::string_view(payload).substr(0, payload.size() - 1)),
      std::runtime_error);
  std::string invalid;
  appendVarint(invalid, 0);
  appendVarint(invalid, 1);
  appendVarint(invalid, 1);
  EXPECT_THROW(decodeTermEntry(invalid), std::runtime_error);
  invalid.clear();
  appendVarint(invalid, 1);
  appendVarint(invalid, 2);
  appendVarint(invalid, 1);
  EXPECT_THROW(decodeTermEntry(invalid), std::runtime_error);
}

TEST(StorageCodecTest, DocTermsRoundTripAndValidation) {
  const std::vector<DocTermEntry> entries = {
      {1, "a"},
      {1, std::string("a\0b", 3)},
      {2, ""},
      {3, "z"},
  };
  const std::string payload = encodeDocTerms(entries);
  const std::vector<DocTermEntry> decoded = decodeDocTerms(payload);
  ASSERT_EQ(decoded.size(), entries.size());
  for (size_t i = 0; i < entries.size(); ++i) {
    EXPECT_EQ(decoded[i].fieldTag, entries[i].fieldTag);
    EXPECT_EQ(decoded[i].term, entries[i].term);
  }

  EXPECT_THROW(encodeDocTerms({{0, "x"}}), std::invalid_argument);
  EXPECT_THROW(decodeDocTerms(""), std::runtime_error);
  EXPECT_THROW(
      decodeDocTerms(std::string_view(payload).substr(0, payload.size() - 1)),
      std::runtime_error);
  EXPECT_THROW(decodeDocTerms(payload + "x"), std::runtime_error);
  std::string invalidTag;
  appendVarint(invalidTag, 1);
  appendVarint(invalidTag, 0);
  appendVarint(invalidTag, 1);
  invalidTag.push_back('x');
  EXPECT_THROW(decodeDocTerms(invalidTag), std::runtime_error);

  EXPECT_THROW(encodeDocTerms({{2, "a"}, {1, "b"}}), std::invalid_argument);
  EXPECT_THROW(encodeDocTerms({{1, "a"}, {1, "a"}}), std::invalid_argument);
  EXPECT_THROW(encodeDocTerms({{1, "b"}, {1, "a"}}), std::invalid_argument);
  std::string unsorted;
  appendVarint(unsorted, 2);
  appendVarint(unsorted, 2);
  appendVarint(unsorted, 1);
  unsorted.push_back('a');
  appendVarint(unsorted, 1);
  appendVarint(unsorted, 1);
  unsorted.push_back('b');
  EXPECT_THROW(decodeDocTerms(unsorted), std::runtime_error);
  std::string duplicate;
  appendVarint(duplicate, 2);
  for (int i = 0; i < 2; ++i) {
    appendVarint(duplicate, 1);
    appendVarint(duplicate, 1);
    duplicate.push_back('a');
  }
  EXPECT_THROW(decodeDocTerms(duplicate), std::runtime_error);
}

TEST(StorageCodecTest, U64RoundTripAndValidation) {
  EXPECT_EQ(decodeU64(encodeU64(std::numeric_limits<uint64_t>::max())),
            std::numeric_limits<uint64_t>::max());
  EXPECT_THROW(decodeU64(""), std::runtime_error);
  EXPECT_THROW(decodeU64(std::string(9, '\0')), std::runtime_error);
}

TEST(StorageCodecTest, SchemaRoundTripAndValidation) {
  RecordMeta schema;
  schema.addField("flag", DataType::Bool);
  schema.addField("small", DataType::Int8, 4);
  schema.addField("f", DataType::Float);  // bits are normalized for floats
  schema.addField("w", DataType::String, 0, 0);
  schema.add(FieldMeta("sparse", 9, DataType::Uint64));
  const std::string payload = encodeSchema(schema);
  const RecordMeta decoded = decodeSchema(payload);
  EXPECT_TRUE(decoded == schema);

  EXPECT_THROW(decodeSchema(""), std::runtime_error);
  EXPECT_THROW(decodeSchema("XXXX" + payload.substr(4)), std::runtime_error);
  std::string wrongVersion = payload;
  wrongVersion[7] = static_cast<char>(wrongVersion[7] + 1);
  EXPECT_THROW(decodeSchema(wrongVersion), std::runtime_error);
  EXPECT_THROW(decodeSchema(payload + "x"), std::runtime_error);
  EXPECT_THROW(decodeSchema(payload.substr(0, payload.size() - 1)),
               std::runtime_error);
}

}  // namespace
}  // namespace storage
}  // namespace moko
