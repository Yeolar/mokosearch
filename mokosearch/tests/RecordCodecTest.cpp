#include "moko/record/RecordCodec.h"

#include <cstdint>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "moko/record/DataType.h"
#include "moko/record/FieldMeta.h"
#include "moko/record/RecordLayout.h"
#include "moko/record/RecordMeta.h"
#include "moko/record/Value.h"

namespace moko {
namespace {

RecordMeta makeSchema() {
  RecordMeta meta;
  meta.addField("flag", DataType::Bool);
  meta.addField("small", DataType::Int8, 4);
  meta.addField("score", DataType::Int32, 12);
  meta.addField("count", DataType::Int64);
  meta.addField("ratio", DataType::Float);
  meta.addField("big", DataType::Uint64);
  meta.addField("text", DataType::String);
  meta.addField("numbers", DataType::Int32, 0, 3);
  meta.addField("words", DataType::String, 0, 2);
  meta.addField("flags", DataType::Bool, 0, 0);
  meta.addField("labels", DataType::String, 0, 0);
  meta.addField("more", DataType::Int16, 8, 0);
  return meta;
}

std::string fromHex(std::string_view hex) {
  auto nibble = [](char c) -> int {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
  };
  if (hex.size() % 2 != 0) {
    throw std::invalid_argument("odd hex string");
  }
  std::string out;
  out.reserve(hex.size() / 2);
  for (size_t i = 0; i < hex.size(); i += 2) {
    const int high = nibble(hex[i]);
    const int low = nibble(hex[i + 1]);
    if (high < 0 || low < 0) {
      throw std::invalid_argument("invalid hex string");
    }
    out.push_back(static_cast<char>((high << 4) | low));
  }
  return out;
}

uint32_t readLE32(const std::string& bytes, size_t offset) {
  uint32_t value = 0;
  std::memcpy(&value, bytes.data() + offset, sizeof(value));
  return value;
}

void writeLE32(std::string& bytes, size_t offset, uint32_t value) {
  std::memcpy(bytes.data() + offset, &value, sizeof(value));
}

void writeLE64(std::string& bytes, size_t offset, int64_t value) {
  std::memcpy(bytes.data() + offset, &value, sizeof(value));
}

std::vector<size_t> blockDataOffsets(const std::string& bytes) {
  std::vector<size_t> offsets;
  size_t cursor = 12 + readLE32(bytes, 4);
  const uint32_t blockCount = readLE32(bytes, 8);
  for (uint32_t i = 0; i < blockCount; ++i) {
    const uint32_t size = readLE32(bytes, cursor);
    cursor += 4;
    offsets.push_back(cursor);
    cursor += size;
  }
  return offsets;
}

TEST(FieldMetaTest, Validation) {
  EXPECT_THROW(FieldMeta("", 1, DataType::String), std::invalid_argument);
  EXPECT_THROW(FieldMeta("a", 0, DataType::String), std::invalid_argument);
  EXPECT_THROW(FieldMeta("a", -1, DataType::String), std::invalid_argument);
  EXPECT_THROW(FieldMeta("a", 65536, DataType::String), std::invalid_argument);
  EXPECT_NO_THROW(FieldMeta("a", 65535, DataType::String));
  EXPECT_THROW(FieldMeta("a", 1, DataType::Unknown), std::invalid_argument);
  EXPECT_THROW(FieldMeta("a", 1, DataType::Bool, 4), std::invalid_argument);
  EXPECT_THROW(FieldMeta("a", 1, DataType::Int8, 9), std::invalid_argument);
  EXPECT_EQ(FieldMeta("a", 1, DataType::Bool).bits(), 1u);
  EXPECT_TRUE(FieldMeta("a", 1, DataType::Bool).isCompact());
  EXPECT_TRUE(FieldMeta("a", 1, DataType::Int8, 4).isCompact());
  EXPECT_EQ(FieldMeta("a", 1, DataType::Int8, 8).bits(), 0u);
  EXPECT_FALSE(FieldMeta("a", 1, DataType::Int8, 8).isCompact());
  EXPECT_TRUE(FieldMeta("a", 1, DataType::Int16, 8).isCompact());
  EXPECT_EQ(FieldMeta("a", 1, DataType::Int16, 16).bits(), 0u);
  EXPECT_EQ(FieldMeta("a", 1, DataType::Float, 32).bits(), 0u);
  EXPECT_EQ(FieldMeta("a", 1, DataType::Float, 2).bits(), 0u);
  EXPECT_EQ(FieldMeta("a", 1, DataType::Double, 64).bits(), 0u);
  EXPECT_EQ(FieldMeta("a", 1, DataType::String, 64).bits(), 0u);
  EXPECT_FALSE(FieldMeta("a", 1, DataType::Float, 32).isCompact());

  RecordMeta canonicalZero;
  canonicalZero.add(FieldMeta("x", 1, DataType::Int32, 0));
  RecordMeta canonicalWidth;
  canonicalWidth.add(FieldMeta("x", 1, DataType::Int32, 32));
  EXPECT_TRUE(canonicalZero == canonicalWidth);

  RecordMeta meta;
  meta.addField("a", DataType::Int32);
  meta.add(FieldMeta("b", 5, DataType::String));
  EXPECT_EQ(meta.maxTag(), 5);
  EXPECT_THROW(meta.addField("a", DataType::String), std::invalid_argument);
  EXPECT_THROW(meta.add(FieldMeta("c", 5, DataType::String)),
               std::invalid_argument);
  EXPECT_EQ(meta.find("b")->tag(), 5);
  EXPECT_EQ(meta.findByTag(1)->name(), "a");
  EXPECT_EQ(meta.find("missing"), nullptr);
  EXPECT_EQ(meta.addField("c", DataType::Bool).find("c")->tag(), 6);
}

TEST(RecordLayoutTest, LayoutOffsetsAndSizes) {
  const RecordCodec codec(makeSchema());
  const RecordLayout& layout = codec.layout();

  EXPECT_EQ(layout.maxTag(), 12);
  EXPECT_EQ(layout.bufferSize(), 96u);
  EXPECT_EQ(layout.bitAreaOffset(), 80u);
  EXPECT_EQ(layout.bitAreaSize(), 8u);
  EXPECT_EQ(layout.hasOffset(), 88u);

  const FieldLayout& flag = layout.field(1);
  EXPECT_TRUE(flag.compact);
  EXPECT_EQ(flag.bitOffset, 0u);
  EXPECT_EQ(flag.itemBitSize, 1u);
  EXPECT_EQ(flag.byteSize, 0u);

  const FieldLayout& small = layout.field(2);
  EXPECT_TRUE(small.compact);
  EXPECT_EQ(small.bitOffset, 1u);
  EXPECT_EQ(small.itemBitSize, 4u);

  const FieldLayout& score = layout.field(3);
  EXPECT_TRUE(score.compact);
  EXPECT_EQ(score.bitOffset, 5u);
  EXPECT_EQ(score.itemBitSize, 12u);

  EXPECT_EQ(layout.field(4).byteOffset, 0u);
  EXPECT_EQ(layout.field(4).byteSize, 8u);
  EXPECT_EQ(layout.field(5).byteOffset, 8u);
  EXPECT_EQ(layout.field(6).byteOffset, 12u);
  EXPECT_EQ(layout.field(7).byteOffset, 20u);
  EXPECT_EQ(layout.field(8).byteOffset, 28u);
  EXPECT_EQ(layout.field(8).itemByteSize, 4u);
  EXPECT_EQ(layout.field(8).byteSize, 12u);
  EXPECT_EQ(layout.field(9).byteOffset, 40u);
  EXPECT_EQ(layout.field(9).byteSize, 16u);
  EXPECT_EQ(layout.field(10).byteOffset, 56u);
  EXPECT_TRUE(layout.field(10).compact);
  EXPECT_EQ(layout.field(10).byteSize, 8u);
  EXPECT_EQ(layout.field(11).byteOffset, 64u);
  EXPECT_EQ(layout.field(12).byteOffset, 72u);
  EXPECT_TRUE(layout.field(12).compact);
  EXPECT_EQ(layout.field(12).bitSize, 0u);
  EXPECT_EQ(layout.field(12).byteSize, 8u);

  EXPECT_THROW(layout.field(0), std::out_of_range);
  EXPECT_THROW(layout.field(13), std::out_of_range);
  EXPECT_TRUE(layout.hasLayout(1));
  EXPECT_FALSE(layout.hasLayout(0));

  std::vector<uint8_t> record(layout.bufferSize(), 0);
  EXPECT_FALSE(layout.hasField(record.data(), 1));
  layout.setHasField(record.data(), 1, true);
  EXPECT_TRUE(layout.hasField(record.data(), 1));
  layout.setHasField(record.data(), 1, false);
  EXPECT_FALSE(layout.hasField(record.data(), 1));
  EXPECT_THROW(layout.hasField(record.data(), 0), std::out_of_range);
  EXPECT_THROW(layout.setHasField(record.data(), 13, true),
               std::out_of_range);
}

TEST(RecordLayoutTest, BitsCrossWordBoundary) {
  std::vector<uint8_t> buffer(32, 0);
  RecordLayout::writeBits(buffer.data(), 0, 64, 0x0123456789ABCDEFULL);
  EXPECT_EQ(buffer[0], 0xEF);
  EXPECT_EQ(buffer[7], 0x01);
  EXPECT_EQ(RecordLayout::readBits(buffer.data(), 0, 64),
            0x0123456789ABCDEFULL);

  // A field starting at bit 60 crosses from the low nibble of word 0 into
  // the high byte of word 1. The value's most significant bit comes first.
  RecordLayout::writeBits(buffer.data(), 60, 12, 0xABC);
  EXPECT_EQ(buffer[0], 0xEA);
  EXPECT_EQ(buffer[1], 0xCD);
  EXPECT_EQ(buffer[15], 0xBC);
  EXPECT_EQ(RecordLayout::readBits(buffer.data(), 60, 12), 0xABCu);
  EXPECT_EQ(RecordLayout::readBits(buffer.data(), 0, 60),
            0x0123456789ABCDEFULL >> 4);

  RecordLayout::writeBits(buffer.data(), 60, 12, 0x321);
  EXPECT_EQ(buffer[0], 0xE3);
  EXPECT_EQ(buffer[1], 0xCD);
  EXPECT_EQ(buffer[15], 0x21);
  EXPECT_EQ(RecordLayout::readBits(buffer.data(), 60, 12), 0x321u);
  EXPECT_EQ(RecordLayout::readBits(buffer.data(), 0, 60),
            0x0123456789ABCDEFULL >> 4);
  EXPECT_THROW(RecordLayout::readBits(buffer.data(), 0, 65),
               std::invalid_argument);
}

TEST(RecordCodecTest, RoundTripAllFieldKinds) {
  const RecordCodec codec(makeSchema());
  const Value document = Value::object({
      {"flag", true},
      {"small", -3},
      {"score", -1000},
      {"count", int64_t{1} << 40},
      {"ratio", 0.5},
      {"big", (uint64_t{1} << 63) + 7},
      {"text", "hello"},
      {"numbers", Value::array({1, 2, 3})},
      {"words", Value::array({"a", ""})},
      {"flags", Value::array({true, false, true})},
      {"labels", Value::array({"x", "y", "x"})},
      {"more", Value::array({-1, 127})},
  });

  const std::string encoded = codec.encode(document);
  ASSERT_GE(encoded.size(), 12u);
  EXPECT_EQ(encoded.substr(0, 4), "MKR1");
  const Value decoded = codec.decode(encoded);
  EXPECT_TRUE(decoded == document);
  EXPECT_EQ(codec.encode(decoded), encoded);
}

TEST(RecordCodecTest, DecodesFromBorrowedUnalignedBuffer) {
  const RecordCodec codec(makeSchema());
  const Value document = Value::object({
      {"flag", true},
      {"small", -3},
      {"score", -1000},
      {"count", int64_t{1} << 40},
      {"ratio", 0.5},
      {"big", (uint64_t{1} << 63) + 7},
      {"text", "hello"},
      {"numbers", Value::array({1, 2, 3})},
      {"words", Value::array({"a", ""})},
      {"flags", Value::array({true, false, true})},
      {"labels", Value::array({"x", "y", "x"})},
      {"more", Value::array({-1, 127})},
  });
  const std::string encoded = codec.encode(document);
  std::string padded = "x" + encoded;
  const Value decoded =
      codec.decode(std::string_view(padded).substr(1));
  EXPECT_TRUE(decoded == document);

  // Decoding from a borrowed view must materialize owned strings.
  padded.assign(padded.size(), '\0');
  EXPECT_EQ(decoded["text"], Value("hello"));
  EXPECT_EQ(decoded["labels"], Value::array({"x", "y", "x"}));
}

TEST(RecordCodecTest, MissingNullAndEmptyValues) {
  const RecordCodec codec(makeSchema());
  const Value partial =
      Value::object({{"flag", true}, {"labels", Value::array({})},
                     {"words", Value::array({"a"})}, {"numbers", Value()}});
  const Value decoded = codec.decode(codec.encode(partial));
  EXPECT_EQ(decoded["flag"], Value(true));
  EXPECT_TRUE(decoded["small"].isNull());
  EXPECT_TRUE(decoded["text"].isNull());
  EXPECT_TRUE(decoded["numbers"].isNull());
  ASSERT_TRUE(decoded["labels"].isArray());
  EXPECT_EQ(decoded["labels"].size(), 0u);
  ASSERT_TRUE(decoded["words"].isArray());
  ASSERT_EQ(decoded["words"].size(), 2u);
  EXPECT_EQ(decoded["words"][0], Value("a"));
  EXPECT_EQ(decoded["words"][1], Value(""));
}

TEST(RecordCodecTest, FixedArraysPadAndTruncate) {
  const RecordCodec codec(makeSchema());
  Value longer = codec.decode(codec.encode(
      Value::object({{"numbers", Value::array({1, 2, 3, 4})}})));
  ASSERT_EQ(longer["numbers"].size(), 3u);
  EXPECT_EQ(longer["numbers"][0], Value(1));
  EXPECT_EQ(longer["numbers"][2], Value(3));

  Value shorter = codec.decode(codec.encode(
      Value::object({{"numbers", Value::array({1})}})));
  ASSERT_EQ(shorter["numbers"].size(), 3u);
  EXPECT_EQ(shorter["numbers"][0], Value(1));
  EXPECT_EQ(shorter["numbers"][1], Value(0));
  EXPECT_EQ(shorter["numbers"][2], Value(0));

  Value strings = codec.decode(
      codec.encode(Value::object({{"words", Value::array({"a"})}})));
  ASSERT_EQ(strings["words"].size(), 2u);
  EXPECT_EQ(strings["words"][0], Value("a"));
  EXPECT_EQ(strings["words"][1], Value(""));

  // Padded empty strings become explicit empty-string blocks when a decoded
  // record is encoded again, so fixed string arrays are semantically stable
  // but not byte-idempotent.
  const Value shortWords =
      Value::object({{"words", Value::array({"a"})}});
  const std::string first = codec.encode(shortWords);
  const Value decodedWords = codec.decode(first);
  const std::string second = codec.encode(decodedWords);
  EXPECT_NE(first.size(), second.size());
  EXPECT_TRUE(codec.decode(second) == decodedWords);

  // Explicit empty fixed arrays are present fields with zero/empty items.
  const Value emptyFixed = codec.decode(codec.encode(
      Value::object({{"numbers", Value::array({})},
                     {"words", Value::array({})}})));
  ASSERT_TRUE(emptyFixed["numbers"].isArray());
  EXPECT_TRUE(emptyFixed["numbers"] == Value::array({0, 0, 0}));
  ASSERT_TRUE(emptyFixed["words"].isArray());
  EXPECT_TRUE(emptyFixed["words"] == Value::array({"", ""}));
}

TEST(RecordCodecTest, SparseTagsAndEmptySchema) {
  RecordMeta meta;
  meta.add(FieldMeta("a", 3, DataType::Int32));
  meta.add(FieldMeta("b", 1, DataType::String));
  RecordCodec codec(meta);
  EXPECT_EQ(codec.layout().bufferSize(), 16u);
  EXPECT_EQ(codec.layout().maxTag(), 3);
  const Value document =
      Value::object({{"a", 123}, {"b", "sparse"}});
  EXPECT_TRUE(codec.decode(codec.encode(document)) == document);

  RecordCodec empty(RecordMeta{});
  const Value value = empty.decode(empty.encode(Value::object()));
  EXPECT_TRUE(value.isObject());
  EXPECT_EQ(value.size(), 0u);
  EXPECT_TRUE(value == Value::object());
}

TEST(RecordCodecTest, BitPackedArraysAcrossWords) {
  RecordMeta meta;
  meta.addField("fixed_bools", DataType::Bool, 0, 70);
  meta.addField("fixed_ints", DataType::Int16, 9, 14);
  meta.addField("var_ints", DataType::Int16, 9, 0);
  RecordCodec codec(meta);

  Value flags = Value::array();
  for (int i = 0; i < 70; ++i) flags.push_back(i % 3 == 0);

  Value fixedInts = Value::array();
  for (int i = 0; i < 14; ++i) fixedInts.push_back(i * 37 - 250);

  Value varInts = Value::array();
  for (int i = 0; i < 20; ++i) varInts.push_back(i * 25 - 240);

  const Value document = Value::object(
      {{"fixed_bools", flags}, {"fixed_ints", fixedInts}, {"var_ints", varInts}});
  const Value decoded = codec.decode(codec.encode(document));
  EXPECT_TRUE(decoded == document);
}

TEST(RecordCodecTest, TypeAndInputValidation) {
  const RecordCodec codec(makeSchema());

  EXPECT_THROW(codec.encode(Value::array()), std::invalid_argument);
  EXPECT_THROW(codec.encode(Value::object({{"unknown", 1}})),
               std::invalid_argument);
  EXPECT_THROW(codec.encode(Value::object({{"text", 1}})),
               std::invalid_argument);
  EXPECT_THROW(codec.encode(Value::object({{"count", "1"}})),
               std::invalid_argument);
  EXPECT_THROW(codec.encode(Value::object({{"flag", 1}})),
               std::invalid_argument);
  EXPECT_THROW(codec.encode(Value::object({{"small", 9}})),
               std::invalid_argument);
  EXPECT_THROW(codec.encode(Value::object({{"score", 3000}})),
               std::invalid_argument);
  EXPECT_THROW(codec.encode(Value::object({{"big", -1}})),
               std::invalid_argument);
  EXPECT_THROW(codec.encode(Value::object({{"numbers", 3}})),
               std::invalid_argument);
  EXPECT_THROW(codec.encode(Value::object({{"labels", Value::array({1})}})),
               std::invalid_argument);

  // Numeric widening is allowed for integral fields when the value is exact.
  const Value widened = codec.decode(
      codec.encode(Value::object({{"small", 7.0}, {"count", 5.0},
                                  {"numbers", Value::array({1.0, 2u, 3})}})));
  EXPECT_EQ(widened["small"], Value(7));
  EXPECT_EQ(widened["count"], Value(5));
  ASSERT_EQ(widened["numbers"].size(), 3u);
  EXPECT_EQ(widened["numbers"][2], Value(3));
  EXPECT_THROW(codec.encode(Value::object({{"count", 1.5}})),
               std::invalid_argument);
  EXPECT_THROW(codec.encode(Value::object({{"count", 1e30}})),
               std::invalid_argument);
}

TEST(RecordCodecTest, CorruptInput) {
  const RecordCodec codec(makeSchema());
  const std::string encoded =
      codec.encode(Value::object({{"text", "ok"}}));
  EXPECT_THROW(codec.decode(""), std::runtime_error);
  EXPECT_THROW(codec.decode("BAD!"), std::runtime_error);
  EXPECT_THROW(codec.decode("XXXX" + encoded.substr(4)), std::runtime_error);
  EXPECT_THROW(codec.decode(encoded.substr(0, encoded.size() - 1)),
               std::runtime_error);
  EXPECT_THROW(codec.decode(encoded + "x"), std::runtime_error);

  RecordMeta withExtra = makeSchema();
  // A string field changes the record buffer size, so the layout check in
  // decode() rejects this record. (A schema with the same buffer size but
  // different field placement is rejected when a Shard opens, via its stored
  // schema.)
  withExtra.addField("extra", DataType::String);
  RecordCodec different(withExtra);
  EXPECT_THROW(different.decode(encoded), std::runtime_error);

  std::string truncatedHeader = encoded;
  truncatedHeader.resize(11);
  EXPECT_THROW(codec.decode(truncatedHeader), std::runtime_error);
}

TEST(RecordCodecTest, CorruptArenaReferencesAndLengths) {
  RecordMeta meta;
  meta.addField("s", DataType::String);
  meta.addField("v", DataType::Int32, 0, 0);
  meta.addField("w", DataType::String, 0, 0);
  RecordCodec codec(meta);
  const Value document =
      Value::object({{"s", "hello"},
                     {"v", Value::array({1, 2})},
                     {"w", Value::array({"a"})}});
  const std::string valid = codec.encode(document);
  const std::vector<size_t> blocks = blockDataOffsets(valid);
  ASSERT_EQ(blocks.size(), 4u);
  ASSERT_TRUE(codec.decode(valid) == document);
  constexpr size_t record = 12;

  {
    std::string bad = valid;
    writeLE32(bad, 4, readLE32(valid, 4) + 1);
    EXPECT_THROW(codec.decode(bad), std::runtime_error);
  }
  {
    std::string bad = valid;
    writeLE32(bad, 8, 0xFFFFFFFFu);
    EXPECT_THROW(codec.decode(bad), std::runtime_error);
  }
  {
    std::string bad = valid;
    writeLE32(bad, blocks[1] - 4, 0xFFFFFFFFu);
    EXPECT_THROW(codec.decode(bad), std::runtime_error);
  }
  {
    std::string bad = valid;
    writeLE32(bad, blocks[0], 100);
    EXPECT_THROW(codec.decode(bad), std::runtime_error);
  }
  {
    std::string bad = valid;
    writeLE32(bad, blocks[1], 1000000);
    EXPECT_THROW(codec.decode(bad), std::runtime_error);
  }
  {
    std::string bad = valid;
    writeLE64(bad, record, 999);
    EXPECT_THROW(codec.decode(bad), std::runtime_error);
  }
  {
    std::string bad = valid;
    writeLE64(bad, record, -1);
    EXPECT_THROW(codec.decode(bad), std::runtime_error);
  }
  {
    std::string bad = valid;
    writeLE64(bad, record + 8, 999);
    EXPECT_THROW(codec.decode(bad), std::runtime_error);
  }
  {
    std::string bad = valid;
    writeLE64(bad, record + 16, 999);
    EXPECT_THROW(codec.decode(bad), std::runtime_error);
  }
  {
    std::string bad = valid;
    writeLE64(bad, blocks[2] + 4, 999);
    EXPECT_THROW(codec.decode(bad), std::runtime_error);
  }
  {
    // A present field with block id 0 decodes as the default empty value.
    std::string zero = valid;
    writeLE64(zero, record, 0);
    writeLE64(zero, record + 8, 0);
    writeLE64(zero, record + 16, 0);
    const Value decoded = codec.decode(zero);
    ASSERT_TRUE(decoded["s"].isString());
    EXPECT_TRUE(decoded["s"].asString().empty());
    ASSERT_TRUE(decoded["v"].isArray());
    EXPECT_TRUE(decoded["v"].asArray().empty());
    ASSERT_TRUE(decoded["w"].isArray());
    EXPECT_TRUE(decoded["w"].asArray().empty());
  }
}

TEST(RecordCodecTest, GoldenEncodingForMixedFieldKinds) {
  // Golden bytes lock the MKR1 envelope, the record layout, bit packing and
  // arena block ordering for a document with mixed field kinds.
  RecordMeta schema = makeSchema();
  RecordCodec codec(schema);
  const Value document = Value::object({
      {"flag", true},
      {"small", -3},
      {"score", -1000},
      {"count", int64_t{1099511627776}},
      {"ratio", 0.5},
      {"big", uint64_t{1234567890123}},
      {"text", "hello"},
      {"numbers", Value::array({1, 2, 3})},
      {"words", Value::array({"a", ""})},
      {"flags", Value::array({true, false, true})},
      {"labels", Value::array({"x", "y", "x"})},
      {"more", Value::array({-1, 127})},
  });
  const std::string expected = fromHex(
      "4d4b5231600000000900000000000000000100000000003fcb04fb711f0100000100000000000000"
      "01000000020000000300000002000000000000000300000000000000040000000000000005000000"
      "0000000009000000000000000000000000000ceefe1f000000000000090000000500000068656c6c"
      "6f05000000010000006104000000000000000c0000000300000000000000000000a01c0000000300"
      "00000600000000000000070000000000000008000000000000000500000001000000780500000001"
      "000000790500000001000000780c000000020000000000000000007fff");
  EXPECT_EQ(codec.encode(document), expected);
  const Value decoded = codec.decode(expected);
  EXPECT_TRUE(decoded["flag"] == Value(true));
  EXPECT_TRUE(decoded["small"] == Value(-3));
  EXPECT_TRUE(decoded["more"] == Value::array({-1, 127}));
}

TEST(RecordCodecTest, GoldenEncodingForAllScalarTypes) {
  RecordMeta schema;
  schema.addField("b1", DataType::Bool);
  schema.addField("b2", DataType::Bool);
  schema.addField("i8c", DataType::Int8, 5);
  schema.addField("i16c", DataType::Int16, 9);
  schema.addField("i32c", DataType::Int32, 13);
  schema.addField("i64c", DataType::Int64, 17);
  schema.addField("u8r", DataType::Uint8);
  schema.addField("u16r", DataType::Uint16);
  schema.addField("u32r", DataType::Uint32);
  schema.addField("u64r", DataType::Uint64);
  schema.addField("i8r", DataType::Int8);
  schema.addField("i16r", DataType::Int16);
  schema.addField("f32", DataType::Float);
  schema.addField("f64", DataType::Double);
  schema.addField("fixed_bits", DataType::Uint8, 7, 12);
  schema.addField("text", DataType::String);
  schema.addField("var_bits", DataType::Int16, 10, 0);
  schema.addField("var_text", DataType::String, 0, 0);

  RecordCodec codec(schema);
  EXPECT_EQ(codec.layout().bufferSize(), 88u);
  EXPECT_EQ(codec.layout().bitAreaOffset(), 54u);
  EXPECT_EQ(codec.layout().maxTag(), 18);
  const Value document = Value::object({
      {"b1", true},
      {"b2", false},
      {"i8c", -7},
      {"i16c", -200},
      {"i32c", -3000},
      {"i64c", -50000},
      {"u8r", 200},
      {"u16r", 60000},
      {"u32r", uint64_t{4000000000}},
      {"u64r", uint64_t{9876543210123}},
      {"i8r", -120},
      {"i16r", -30000},
      {"f32", 1.5},
      {"f64", -2.25},
      {"fixed_bits",
       Value::array({0, 1, 2, 31, 32, 33, 63, 62, 10, 20, 30, 40})},
      {"text", "string"},
      {"var_bits", Value::array({-500, -1, 0, 1, 500, 511, -512, 10})},
      {"var_text", Value::array({"x", "", "yz"})},
  });
  // The golden bytes cover every scalar type, a fixed bit-packed array whose
  // elements cross a 64-bit word boundary, and a bit area that starts at an
  // unaligned byte offset.
  const std::string expected = fromHex(
      "4d4b52315800000006000000c860ea00286bee8b82d98ffb08000088d08a0000c03f000000000000"
      "02c00100000000000000020000000000000003000000000000001000c0f244a238b3ca4351f87e21"
      "d0470000000000000000feff07000000000000000a00000006000000737472696e67140000000800"
      "0000f81f7d0100f03f830000000000000a001c000000030000000400000000000000050000000000"
      "0000060000000000000005000000010000007804000000000000000600000002000000797a");
  EXPECT_EQ(codec.encode(document), expected);

  const Value decoded = codec.decode(expected);
  // Compact signed fields decode as two's complement.
  EXPECT_TRUE(decoded["i8c"] == Value(-7));
  EXPECT_TRUE(decoded["i16c"] == Value(-200));
  EXPECT_TRUE(decoded["i32c"] == Value(-3000));
  EXPECT_TRUE(decoded["i64c"] == Value(-50000));
  EXPECT_TRUE(decoded["fixed_bits"] ==
              Value::array({0, 1, 2, 31, 32, 33, 63, 62, 10, 20, 30, 40}));
  EXPECT_TRUE(decoded["var_text"] == Value::array({"x", "", "yz"}));
  EXPECT_TRUE(decoded["u64r"] == Value(uint64_t{9876543210123}));
  EXPECT_TRUE(decoded["f64"] == Value(-2.25));
}

}  // namespace
}  // namespace moko
