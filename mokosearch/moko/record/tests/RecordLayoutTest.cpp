#include "moko/record/RecordLayout.h"

#include <cstdint>
#include <stdexcept>
#include <vector>

#include <gtest/gtest.h>

#include "moko/record/DataType.h"
#include "moko/record/FieldMeta.h"
#include "moko/record/RecordMeta.h"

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

TEST(RecordLayoutTest, LayoutOffsetsAndSizes) {
  const RecordLayout layout(makeSchema());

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
  EXPECT_THROW(RecordLayout::writeBits(buffer.data(), 0, 65, 1),
               std::invalid_argument);

  // Zero-width reads/writes are no-ops.
  const std::vector<uint8_t> before = buffer;
  EXPECT_EQ(RecordLayout::readBits(buffer.data(), 0, 0), 0u);
  RecordLayout::writeBits(buffer.data(), 0, 0, ~uint64_t{0});
  EXPECT_EQ(buffer, before);
}

TEST(RecordLayoutTest, EmptyAndSparseLayouts) {
  const RecordLayout empty(RecordMeta{});
  EXPECT_EQ(empty.maxTag(), 0);
  EXPECT_EQ(empty.bufferSize(), 8u);
  EXPECT_EQ(empty.bitAreaOffset(), 0u);
  EXPECT_EQ(empty.bitAreaSize(), 0u);
  EXPECT_EQ(empty.hasOffset(), 0u);
  EXPECT_FALSE(empty.hasLayout(0));
  EXPECT_FALSE(empty.hasLayout(1));
  EXPECT_THROW(empty.field(1), std::out_of_range);

  RecordMeta sparse;
  sparse.add(FieldMeta("a", 3, DataType::Int32));
  sparse.add(FieldMeta("b", 1, DataType::String));
  const RecordLayout layout(sparse);
  EXPECT_EQ(layout.maxTag(), 3);
  EXPECT_EQ(layout.bufferSize(), 16u);
  EXPECT_EQ(layout.bitAreaOffset(), 12u);
  EXPECT_EQ(layout.bitAreaSize(), 0u);
  EXPECT_EQ(layout.hasOffset(), 12u);
  EXPECT_TRUE(layout.hasLayout(1));
  EXPECT_FALSE(layout.hasLayout(2));
  EXPECT_TRUE(layout.hasLayout(3));
  EXPECT_EQ(layout.field(3).byteOffset, 0u);
  EXPECT_EQ(layout.field(3).byteSize, 4u);
  EXPECT_EQ(layout.field(1).byteOffset, 4u);
  EXPECT_EQ(layout.field(1).byteSize, 8u);

  std::vector<uint8_t> record(layout.bufferSize(), 0);
  EXPECT_THROW(layout.hasField(record.data(), 2), std::out_of_range);
  layout.setHasField(record.data(), 1, true);
  layout.setHasField(record.data(), 3, true);
  EXPECT_TRUE(layout.hasField(record.data(), 1));
  EXPECT_TRUE(layout.hasField(record.data(), 3));
}

}  // namespace
}  // namespace moko
