#include "moko/record/RecordLayout.h"

#include <algorithm>
#include <stdexcept>
#include <string>

#include "moko/record/DataType.h"

namespace moko {

RecordLayout::RecordLayout(const RecordMeta& meta) : maxTag_(meta.maxTag()) {
  blocks_.assign(static_cast<size_t>(maxTag_) + 1, FieldLayout{});

  for (const FieldMeta& field : meta) {
    FieldLayout block;
    block.tag = field.tag();
    block.compact = field.isCompact();
    if (block.compact) {
      block.itemBitSize = field.bits();
      block.bitSize =
          block.itemBitSize * static_cast<size_t>(field.count());
    } else {
      block.itemByteSize = dataTypeSize(field.type());
      block.byteSize =
          block.itemByteSize * static_cast<size_t>(field.count());
    }
    if (field.isVarArray()) {
      block.byteSize = sizeof(int64_t);
    }
    blocks_[static_cast<size_t>(field.tag())] = block;
  }

  size_t byteCursor = 0;
  for (const FieldMeta& field : meta) {
    if (!field.isCompact() || field.isVarArray()) {
      FieldLayout& block = blocks_[static_cast<size_t>(field.tag())];
      block.byteOffset = byteCursor;
      byteCursor += block.byteSize;
    }
  }

  size_t bitCursor = 0;
  for (const FieldMeta& field : meta) {
    if (field.isCompact() && !field.isVarArray()) {
      FieldLayout& block = blocks_[static_cast<size_t>(field.tag())];
      block.bitOffset = bitCursor;
      bitCursor += block.bitSize;
    }
  }

  bitAreaOffset_ = byteCursor;
  bitAreaSize_ = ((bitCursor + 63) / 64) * 8;
  byteCursor += bitAreaSize_;
  hasOffset_ = byteCursor;
  byteCursor += (static_cast<size_t>(maxTag_) + 1 + 7) / 8;
  bufferSize_ = ((byteCursor + 7) / 8) * 8;
}

bool RecordLayout::hasLayout(int tag) const {
  return tag >= 1 && tag <= maxTag_ &&
         blocks_[static_cast<size_t>(tag)].tag == tag;
}

const FieldLayout& RecordLayout::field(int tag) const {
  if (!hasLayout(tag)) {
    throw std::out_of_range("moko: no layout for field tag " +
                            std::to_string(tag));
  }
  return blocks_[static_cast<size_t>(tag)];
}

bool RecordLayout::hasField(const void* buf, int tag) const {
  if (!hasLayout(tag)) {
    throw std::out_of_range("moko: no layout for field tag " +
                            std::to_string(tag));
  }
  const auto* bytes = static_cast<const uint8_t*>(buf) + hasOffset_;
  return ((bytes[static_cast<size_t>(tag) >> 3] >>
           (static_cast<size_t>(tag) & 7)) &
          1U) != 0;
}

void RecordLayout::setHasField(void* buf, int tag, bool present) const {
  if (!hasLayout(tag)) {
    throw std::out_of_range("moko: no layout for field tag " +
                            std::to_string(tag));
  }
  auto* bytes = static_cast<uint8_t*>(buf) + hasOffset_;
  auto& byte = bytes[static_cast<size_t>(tag) >> 3];
  const uint8_t mask =
      static_cast<uint8_t>(1U << (static_cast<size_t>(tag) & 7));
  if (present) {
    byte = static_cast<uint8_t>(byte | mask);
  } else {
    byte = static_cast<uint8_t>(byte & ~mask);
  }
}

uint64_t RecordLayout::readBits(const uint8_t* base,
                                size_t bitOffset,
                                unsigned width) {
  if (width == 0) return 0;
  if (width > 64) {
    throw std::invalid_argument("moko: bit width must be <= 64");
  }
  uint64_t value = 0;
  for (unsigned i = 0; i < width; ++i) {
    const size_t position = bitOffset + i;
    const size_t word = position / 64;
    const unsigned bitInWord =
        63 - static_cast<unsigned>(position % 64);
    const uint8_t byte = base[word * 8 + (bitInWord >> 3)];
    value = (value << 1) |
            static_cast<uint64_t>((byte >> (bitInWord & 7)) & 1u);
  }
  return value;
}

void RecordLayout::writeBits(uint8_t* base,
                             size_t bitOffset,
                             unsigned width,
                             uint64_t value) {
  if (width == 0) return;
  if (width > 64) {
    throw std::invalid_argument("moko: bit width must be <= 64");
  }
  for (unsigned i = 0; i < width; ++i) {
    const size_t position = bitOffset + i;
    const size_t word = position / 64;
    const unsigned bitInWord =
        63 - static_cast<unsigned>(position % 64);
    const uint64_t bit = (value >> (width - 1 - i)) & 1u;
    uint8_t& byte = base[word * 8 + (bitInWord >> 3)];
    const uint8_t mask =
        static_cast<uint8_t>(1u << (bitInWord & 7));
    if (bit != 0) {
      byte = static_cast<uint8_t>(byte | mask);
    } else {
      byte = static_cast<uint8_t>(byte & ~mask);
    }
  }
}

}  // namespace moko
