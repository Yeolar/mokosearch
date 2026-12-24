#include "moko/record/RecordCodec.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <type_traits>
#include <utility>
#include <vector>

#include "moko/record/DataType.h"

namespace moko {

namespace {

using Bytes = std::vector<uint8_t>;

void appendU32(std::string& out, uint32_t value) {
  char buffer[4];
  std::memcpy(buffer, &value, sizeof(value));
  out.append(buffer, sizeof(buffer));
}

uint32_t readU32(const uint8_t* data) {
  uint32_t value = 0;
  std::memcpy(&value, data, sizeof(value));
  return value;
}

[[noreturn]] void corrupt(std::string_view message) {
  throw std::runtime_error("moko: corrupt record: " + std::string(message));
}

[[noreturn]] void fieldError(const FieldMeta& meta, std::string_view message) {
  throw std::invalid_argument("moko: field '" + meta.name() + "': " +
                              std::string(message));
}

class Arena {
 public:
  uint32_t add(Bytes block) {
    if (blocks_.size() >= std::numeric_limits<uint32_t>::max()) {
      throw std::length_error("moko: record arena has too many blocks");
    }
    blocks_.push_back(std::move(block));
    return static_cast<uint32_t>(blocks_.size());
  }

  uint32_t addString(std::string_view text) {
    if (text.size() > std::numeric_limits<uint32_t>::max()) {
      throw std::length_error("moko: record string is too long");
    }
    const auto length = static_cast<uint32_t>(text.size());
    Bytes block(4 + text.size());
    std::memcpy(block.data(), &length, sizeof(length));
    if (!text.empty()) {
      std::memcpy(block.data() + 4, text.data(), text.size());
    }
    return add(std::move(block));
  }

  size_t size() const { return blocks_.size(); }

  const Bytes& get(uint32_t id) const {
    if (id == 0 || id > blocks_.size()) {
      corrupt("arena block id out of range");
    }
    return blocks_[id - 1];
  }

  Bytes& mutableBlock(uint32_t id) {
    if (id == 0 || id > blocks_.size()) {
      corrupt("arena block id out of range");
    }
    return blocks_[id - 1];
  }

  const std::vector<Bytes>& blocks() const { return blocks_; }

 private:
  std::vector<Bytes> blocks_;
};

/// Non-owning view of the arena blocks during decode. The blocks point into
/// the caller's encoded record, so decoding avoids copying the record buffer
/// and every arena block before materializing the Value.
class ArenaView {
 public:
  void add(std::string_view block) { blocks_.push_back(block); }
  size_t size() const { return blocks_.size(); }

  std::string_view get(uint32_t id) const {
    if (id == 0 || id > blocks_.size()) {
      corrupt("arena block id out of range");
    }
    return blocks_[id - 1];
  }

 private:
  std::vector<std::string_view> blocks_;
};

template <class T>
T signedFromValue(const Value& value, const FieldMeta& meta) {
  if (value.isInt()) {
    const int64_t number = value.asInt();
    if (number < static_cast<int64_t>(std::numeric_limits<T>::min()) ||
        number > static_cast<int64_t>(std::numeric_limits<T>::max())) {
      fieldError(meta, "integer out of range");
    }
    return static_cast<T>(number);
  }
  if (value.isUint()) {
    const uint64_t number = value.asUint();
    if (number > static_cast<uint64_t>(std::numeric_limits<T>::max())) {
      fieldError(meta, "integer out of range");
    }
    return static_cast<T>(number);
  }
  if (value.isDouble()) {
    const double number = value.asDouble();
    if (!std::isfinite(number) || std::trunc(number) != number) {
      fieldError(meta, "expected an integral number");
    }
    if constexpr (sizeof(T) == 8) {
      if (number < -9223372036854775808.0 ||
          number >= 9223372036854775808.0) {
        fieldError(meta, "integer out of range");
      }
    } else {
      if (number < static_cast<double>(std::numeric_limits<T>::min()) ||
          number > static_cast<double>(std::numeric_limits<T>::max())) {
        fieldError(meta, "integer out of range");
      }
    }
    return static_cast<T>(number);
  }
  fieldError(meta, "expected an integer");
}

template <class T>
T unsignedFromValue(const Value& value, const FieldMeta& meta) {
  if (value.isInt()) {
    const int64_t number = value.asInt();
    if (number < 0 ||
        static_cast<uint64_t>(number) >
            static_cast<uint64_t>(std::numeric_limits<T>::max())) {
      fieldError(meta, "unsigned integer out of range");
    }
    return static_cast<T>(number);
  }
  if (value.isUint()) {
    const uint64_t number = value.asUint();
    if (number > static_cast<uint64_t>(std::numeric_limits<T>::max())) {
      fieldError(meta, "unsigned integer out of range");
    }
    return static_cast<T>(number);
  }
  if (value.isDouble()) {
    const double number = value.asDouble();
    if (!std::isfinite(number) || std::trunc(number) != number) {
      fieldError(meta, "expected an integral number");
    }
    if (number < 0.0) {
      fieldError(meta, "unsigned integer out of range");
    }
    if constexpr (sizeof(T) == 8) {
      if (number >= 18446744073709551616.0) {
        fieldError(meta, "unsigned integer out of range");
      }
    } else {
      if (number > static_cast<double>(std::numeric_limits<T>::max())) {
        fieldError(meta, "unsigned integer out of range");
      }
    }
    return static_cast<T>(number);
  }
  fieldError(meta, "expected an unsigned integer");
}

template <class T>
T floatingFromValue(const Value& value, const FieldMeta& meta) {
  if (value.isDouble()) {
    return static_cast<T>(value.asDouble());
  }
  if (value.isInt()) {
    return static_cast<T>(value.asInt());
  }
  if (value.isUint()) {
    return static_cast<T>(value.asUint());
  }
  fieldError(meta, "expected a number");
}

bool boolFromValue(const Value& value, const FieldMeta& meta) {
  if (!value.isBool()) fieldError(meta, "expected a bool");
  return value.asBool();
}

template <class T>
void checkCompactRange(T value, const FieldMeta& meta) {
  if (!meta.isCompact()) return;
  if constexpr (std::is_signed_v<T>) {
    const int64_t number = static_cast<int64_t>(value);
    const int64_t minimum = -(int64_t{1} << (meta.bits() - 1));
    const int64_t maximum = (int64_t{1} << (meta.bits() - 1)) - 1;
    if (number < minimum || number > maximum) {
      fieldError(meta, "value out of range for the field bit width");
    }
  } else {
    const uint64_t number = static_cast<uint64_t>(value);
    const uint64_t maximum = (uint64_t{1} << meta.bits()) - 1;
    if (number > maximum) {
      fieldError(meta, "value out of range for the field bit width");
    }
  }
}

std::string stringFromValue(const Value& value, const FieldMeta& meta) {
  if (!value.isString()) fieldError(meta, "expected a string");
  return value.asString();
}

template <class T>
T compactSigned(uint64_t raw, unsigned bits) {
  const uint64_t signBit = uint64_t{1} << (bits - 1);
  int64_t value = 0;
  if ((raw & signBit) != 0) {
    value = static_cast<int64_t>(raw & (signBit - 1)) -
            static_cast<int64_t>(signBit);
  } else {
    value = static_cast<int64_t>(raw);
  }
  return static_cast<T>(value);
}

void writeNumeric(const FieldMeta& meta,
                  const Value& value,
                  uint8_t* bytes,
                  uint8_t* bits,
                  const FieldLayout& block,
                  size_t index) {
  const size_t bitPos = block.bitOffset + index * block.itemBitSize;
  uint8_t* slot = bytes + block.byteOffset + index * block.itemByteSize;

  switch (meta.type()) {
    case DataType::Bool: {
      const bool boolValue = boolFromValue(value, meta);
      if (meta.isCompact()) {
        RecordLayout::writeBits(bits, bitPos, 1, boolValue ? 1 : 0);
      } else {
        std::memcpy(slot, &boolValue, sizeof(boolValue));
      }
      break;
    }
#define MOKO_WRITE_INT(ctype, dtype)                                      \
    case DataType::dtype: {                                               \
      const ctype typed = signedFromValue<ctype>(value, meta);            \
      checkCompactRange(typed, meta);                                     \
      if (meta.isCompact()) {                                             \
        RecordLayout::writeBits(bits, bitPos, meta.bits(),                \
                                static_cast<uint64_t>(typed));            \
      } else {                                                            \
        std::memcpy(slot, &typed, sizeof(typed));                         \
      }                                                                   \
      break;                                                              \
    }

      MOKO_WRITE_INT(int8_t, Int8)
      MOKO_WRITE_INT(int16_t, Int16)
      MOKO_WRITE_INT(int32_t, Int32)
      MOKO_WRITE_INT(int64_t, Int64)
#undef MOKO_WRITE_INT
#define MOKO_WRITE_UINT(ctype, dtype)                                     \
    case DataType::dtype: {                                               \
      const ctype typed = unsignedFromValue<ctype>(value, meta);          \
      checkCompactRange(typed, meta);                                     \
      if (meta.isCompact()) {                                             \
        RecordLayout::writeBits(bits, bitPos, meta.bits(), typed);        \
      } else {                                                            \
        std::memcpy(slot, &typed, sizeof(typed));                         \
      }                                                                   \
      break;                                                              \
    }

      MOKO_WRITE_UINT(uint8_t, Uint8)
      MOKO_WRITE_UINT(uint16_t, Uint16)
      MOKO_WRITE_UINT(uint32_t, Uint32)
      MOKO_WRITE_UINT(uint64_t, Uint64)
#undef MOKO_WRITE_UINT
    case DataType::Float: {
      const float typed = floatingFromValue<float>(value, meta);
      std::memcpy(slot, &typed, sizeof(typed));
      break;
    }
    case DataType::Double: {
      const double typed = floatingFromValue<double>(value, meta);
      std::memcpy(slot, &typed, sizeof(typed));
      break;
    }
    case DataType::String:
    case DataType::Unknown:
      fieldError(meta, "internal error: invalid numeric field type");
  }
}

Value readNumeric(const FieldMeta& meta,
                  const uint8_t* bytes,
                  const uint8_t* bits,
                  const FieldLayout& block,
                  size_t index) {
  const size_t bitPos = block.bitOffset + index * block.itemBitSize;
  const uint8_t* slot = bytes + block.byteOffset + index * block.itemByteSize;

  switch (meta.type()) {
    case DataType::Bool: {
      if (meta.isCompact()) {
        return Value(RecordLayout::readBits(bits, bitPos, 1) != 0);
      }
      bool boolValue = false;
      std::memcpy(&boolValue, slot, sizeof(boolValue));
      return Value(boolValue);
    }
#define MOKO_READ_INT(ctype, dtype)                                       \
    case DataType::dtype: {                                               \
      ctype typed{};                                                      \
      if (meta.isCompact()) {                                             \
        typed = compactSigned<ctype>(                                     \
            RecordLayout::readBits(bits, bitPos, meta.bits()),            \
            meta.bits());                                                 \
      } else {                                                            \
        std::memcpy(&typed, slot, sizeof(typed));                         \
      }                                                                   \
      return Value(static_cast<int64_t>(typed));                          \
    }

      MOKO_READ_INT(int8_t, Int8)
      MOKO_READ_INT(int16_t, Int16)
      MOKO_READ_INT(int32_t, Int32)
      MOKO_READ_INT(int64_t, Int64)
#undef MOKO_READ_INT
#define MOKO_READ_UINT(ctype, dtype)                                      \
    case DataType::dtype: {                                               \
      ctype typed{};                                                      \
      if (meta.isCompact()) {                                             \
        typed = static_cast<ctype>(                                       \
            RecordLayout::readBits(bits, bitPos, meta.bits()));           \
      } else {                                                            \
        std::memcpy(&typed, slot, sizeof(typed));                         \
      }                                                                   \
      return Value(static_cast<uint64_t>(typed));                         \
    }

      MOKO_READ_UINT(uint8_t, Uint8)
      MOKO_READ_UINT(uint16_t, Uint16)
      MOKO_READ_UINT(uint32_t, Uint32)
      MOKO_READ_UINT(uint64_t, Uint64)
#undef MOKO_READ_UINT
    case DataType::Float: {
      float typed = 0;
      std::memcpy(&typed, slot, sizeof(typed));
      return Value(static_cast<double>(typed));
    }
    case DataType::Double: {
      double typed = 0;
      std::memcpy(&typed, slot, sizeof(typed));
      return Value(typed);
    }
    case DataType::String:
    case DataType::Unknown:
      corrupt("invalid numeric field type");
  }
}

std::string_view readString(const ArenaView& arena, int64_t offset) {
  if (offset == 0) return {};
  if (offset < 0 ||
      static_cast<uint64_t>(offset) >
          std::numeric_limits<uint32_t>::max()) {
    corrupt("string block id out of range");
  }
  const std::string_view block = arena.get(static_cast<uint32_t>(offset));
  if (block.size() < 4) corrupt("truncated string block");
  const uint32_t length =
      readU32(reinterpret_cast<const uint8_t*>(block.data()));
  if (block.size() - 4 < length) corrupt("truncated string payload");
  return std::string_view(block.data() + 4, length);
}

void writeString(const FieldMeta& meta,
                 const Value& value,
                 uint8_t* slot,
                 Arena& arena) {
  const std::string text = stringFromValue(value, meta);
  const int64_t offset = arena.addString(text);
  std::memcpy(slot, &offset, sizeof(offset));
}

void encodeField(const FieldMeta& meta,
                 const FieldLayout& block,
                 const Value& value,
                 uint8_t* record,
                 uint8_t* bits,
                 Arena& arena) {
  if (!meta.isArray()) {
    if (meta.type() == DataType::String) {
      writeString(meta, value, record + block.byteOffset, arena);
    } else {
      writeNumeric(meta, value, record, bits, block, 0);
    }
    return;
  }

  if (!value.isArray()) fieldError(meta, "expected an array");
  const auto& items = value.asArray();

  if (meta.isFixArray()) {
    const size_t count = std::min<size_t>(items.size(), meta.count());
    for (size_t i = 0; i < count; ++i) {
      if (meta.type() == DataType::String) {
        writeString(meta, items[i],
                    record + block.byteOffset + i * block.itemByteSize, arena);
      } else {
        writeNumeric(meta, items[i], record, bits, block, i);
      }
    }
    return;
  }

  if (items.size() > std::numeric_limits<uint32_t>::max()) {
    throw std::length_error("moko: array field '" + meta.name() + "' is too long");
  }
  const size_t count = items.size();
  if (meta.type() == DataType::String) {
    // Allocate the array block first, then the string blocks. The order is
    // part of the deterministic record encoding.
    const size_t dataSize = count * sizeof(int64_t);
    if (dataSize > std::numeric_limits<uint32_t>::max() - 4) {
      throw std::length_error("moko: array field '" + meta.name() +
                              "' is too long");
    }
    Bytes arrayBlock(4 + dataSize, 0);
    const auto arrayCount = static_cast<uint32_t>(count);
    std::memcpy(arrayBlock.data(), &arrayCount, sizeof(arrayCount));
    const uint32_t arrayId = arena.add(std::move(arrayBlock));
    std::vector<int64_t> offsets(count, 0);
    for (size_t i = 0; i < count; ++i) {
      const std::string text = stringFromValue(items[i], meta);
      offsets[i] = arena.addString(text);
    }
    Bytes& mutableBlock = arena.mutableBlock(arrayId);
    if (!offsets.empty()) {
      std::memcpy(mutableBlock.data() + 4, offsets.data(), dataSize);
    }
    const int64_t offset = arrayId;
    std::memcpy(record + block.byteOffset, &offset, sizeof(offset));
    return;
  }

  Bytes data;
  if (meta.isCompact()) {
    const size_t dataSize =
        ((count * block.itemBitSize + 63) / 64) * 8;
    data.assign(dataSize, 0);
    FieldLayout local = block;
    local.byteOffset = 0;
    local.bitOffset = 0;
    for (size_t i = 0; i < count; ++i) {
      writeNumeric(meta, items[i], data.data(), data.data(), local, i);
    }
  } else {
    data.assign(count * block.itemByteSize, 0);
    FieldLayout local = block;
    local.byteOffset = 0;
    local.bitOffset = 0;
    for (size_t i = 0; i < count; ++i) {
      writeNumeric(meta, items[i], data.data(), data.data(), local, i);
    }
  }

  if (data.size() > std::numeric_limits<uint32_t>::max() - 4) {
    throw std::length_error("moko: array field '" + meta.name() + "' is too long");
  }
  Bytes arrayBlock(4 + data.size());
  const auto arrayCount = static_cast<uint32_t>(count);
  std::memcpy(arrayBlock.data(), &arrayCount, sizeof(arrayCount));
  if (!data.empty()) {
    std::memcpy(arrayBlock.data() + 4, data.data(), data.size());
  }
  const int64_t offset = arena.add(std::move(arrayBlock));
  std::memcpy(record + block.byteOffset, &offset, sizeof(offset));
}

Value decodeField(const FieldMeta& meta,
                  const FieldLayout& block,
                  const uint8_t* record,
                  const uint8_t* bits,
                  const ArenaView& arena) {
  if (!meta.isArray()) {
    if (meta.type() == DataType::String) {
      int64_t offset = 0;
      std::memcpy(&offset, record + block.byteOffset, sizeof(offset));
      return Value(readString(arena, offset));
    }
    return readNumeric(meta, record, bits, block, 0);
  }

  Value result = Value::array();
  auto& items = result.asArray();

  if (meta.isFixArray()) {
    items.reserve(meta.count());
    for (size_t i = 0; i < meta.count(); ++i) {
      if (meta.type() == DataType::String) {
        int64_t offset = 0;
        std::memcpy(&offset,
                    record + block.byteOffset + i * block.itemByteSize,
                    sizeof(offset));
        items.emplace_back(readString(arena, offset));
      } else {
        items.emplace_back(readNumeric(meta, record, bits, block, i));
      }
    }
    return result;
  }

  int64_t offset = 0;
  std::memcpy(&offset, record + block.byteOffset, sizeof(offset));
  if (offset == 0) return result;
  if (offset < 0 ||
      static_cast<uint64_t>(offset) >
          std::numeric_limits<uint32_t>::max()) {
    corrupt("array block id out of range");
  }
  const std::string_view arrayBlock = arena.get(static_cast<uint32_t>(offset));
  if (arrayBlock.size() < 4) corrupt("truncated array block");
  const auto* arrayBytes =
      reinterpret_cast<const uint8_t*>(arrayBlock.data());
  const uint32_t count = readU32(arrayBytes);
  const uint8_t* data = arrayBytes + 4;

  if (meta.type() == DataType::String) {
    const size_t needed = static_cast<size_t>(count) * sizeof(int64_t);
    if (arrayBlock.size() - 4 < needed) {
      corrupt("truncated string array block");
    }
    items.reserve(count);
    for (size_t i = 0; i < count; ++i) {
      int64_t stringOffset = 0;
      std::memcpy(&stringOffset, data + i * sizeof(int64_t),
                  sizeof(stringOffset));
      items.emplace_back(readString(arena, stringOffset));
    }
    return result;
  }

  if (meta.isCompact()) {
    const size_t needed =
        ((static_cast<size_t>(count) * block.itemBitSize + 63) / 64) * 8;
    if (arrayBlock.size() - 4 < needed) {
      corrupt("truncated compact array block");
    }
  } else {
    const size_t needed =
        static_cast<size_t>(count) * block.itemByteSize;
    if (arrayBlock.size() - 4 < needed) {
      corrupt("truncated array block");
    }
  }

  FieldLayout local = block;
  local.byteOffset = 0;
  local.bitOffset = 0;
  items.reserve(count);
  for (size_t i = 0; i < count; ++i) {
    items.emplace_back(readNumeric(meta, data, data, local, i));
  }
  return result;
}

}  // namespace

RecordCodec::RecordCodec(RecordMeta schema)
    : schema_(std::move(schema)), layout_(schema_) {}

std::string RecordCodec::encode(const Value& document) const {
  if (!document.isObject()) {
    throw std::invalid_argument("moko: document must be an object");
  }
  for (const auto& item : document.asObject()) {
    if (schema_.find(item.first) == nullptr) {
      throw std::invalid_argument("moko: unknown document field '" +
                                  item.first + "'");
    }
  }

  Bytes record(layout_.bufferSize(), 0);
  uint8_t* bits = record.data() + layout_.bitAreaOffset();
  Arena arena;

  for (const FieldMeta& meta : schema_.fields()) {
    const Value* value = document.find(meta.name());
    if (value == nullptr || value->isNull()) continue;
    encodeField(meta, layout_.field(meta.tag()), *value, record.data(), bits,
                arena);
    layout_.setHasField(record.data(), meta.tag(), true);
  }

  if (record.size() > std::numeric_limits<uint32_t>::max()) {
    throw std::length_error("moko: record buffer is too large");
  }
  if (arena.size() > std::numeric_limits<uint32_t>::max()) {
    throw std::length_error("moko: record arena has too many blocks");
  }

  std::string out;
  out.append(kMagic, sizeof(kMagic));
  appendU32(out, static_cast<uint32_t>(record.size()));
  appendU32(out, static_cast<uint32_t>(arena.size()));
  out.append(reinterpret_cast<const char*>(record.data()), record.size());
  for (const Bytes& block : arena.blocks()) {
    if (block.size() > std::numeric_limits<uint32_t>::max()) {
      throw std::length_error("moko: record arena block is too large");
    }
    appendU32(out, static_cast<uint32_t>(block.size()));
    out.append(reinterpret_cast<const char*>(block.data()), block.size());
  }
  return out;
}

Value RecordCodec::decode(std::string_view value) const {
  if (value.size() < 12) corrupt("truncated header");
  if (std::memcmp(value.data(), kMagic, sizeof(kMagic)) != 0) {
    corrupt("invalid magic");
  }
  const auto* raw = reinterpret_cast<const uint8_t*>(value.data());
  const uint32_t recordSize = readU32(raw + 4);
  const uint32_t blockCount = readU32(raw + 8);
  if (recordSize != layout_.bufferSize()) {
    corrupt("record size does not match schema layout");
  }
  size_t cursor = 12;
  if (value.size() - cursor < recordSize) corrupt("truncated record buffer");
  const uint8_t* record = raw + cursor;
  cursor += recordSize;

  if (blockCount > (value.size() - cursor) / 4) {
    corrupt("truncated arena block headers");
  }
  ArenaView arena;
  for (uint32_t i = 0; i < blockCount; ++i) {
    if (value.size() - cursor < 4) corrupt("truncated arena block header");
    const uint32_t blockSize = readU32(raw + cursor);
    cursor += 4;
    if (value.size() - cursor < blockSize) corrupt("truncated arena block");
    arena.add(std::string_view(reinterpret_cast<const char*>(raw + cursor),
                               blockSize));
    cursor += blockSize;
  }
  if (cursor != value.size()) corrupt("trailing bytes after arena");

  Value document = Value::object();
  const uint8_t* bits = record + layout_.bitAreaOffset();
  for (const FieldMeta& meta : schema_.fields()) {
    if (!layout_.hasField(record, meta.tag())) {
      document.set(meta.name(), Value());
      continue;
    }
    document.set(meta.name(),
                 decodeField(meta, layout_.field(meta.tag()), record, bits,
                             arena));
  }
  return document;
}

}  // namespace moko
