#include "moko/record/RecordMeta.h"

#include <algorithm>
#include <stdexcept>
#include <utility>

namespace moko {

RecordMeta::RecordMeta(Fields fields) {
  for (auto& field : fields) add(std::move(field));
}

RecordMeta& RecordMeta::add(FieldMeta meta) {
  if (nameIndex_.find(meta.name()) != nameIndex_.end()) {
    throw std::invalid_argument("moko: duplicate field name '" + meta.name() +
                                "'");
  }
  if (tagIndex_.find(meta.tag()) != tagIndex_.end()) {
    throw std::invalid_argument("moko: duplicate field tag " +
                                std::to_string(meta.tag()));
  }
  nameIndex_.emplace(meta.name(), fields_.size());
  tagIndex_.emplace(meta.tag(), fields_.size());
  maxTag_ = std::max(maxTag_, meta.tag());
  fields_.push_back(std::move(meta));
  return *this;
}

RecordMeta& RecordMeta::addField(std::string name,
                                 DataType type,
                                 unsigned bits,
                                 unsigned count) {
  if (maxTag_ >= 65535) {
    throw std::invalid_argument("moko: too many fields / field tag overflow");
  }
  return add(FieldMeta(std::move(name), maxTag_ + 1, type, bits, count));
}

const FieldMeta* RecordMeta::find(std::string_view name) const {
  auto it = nameIndex_.find(name);
  return it == nameIndex_.end() ? nullptr : &fields_[it->second];
}

const FieldMeta* RecordMeta::findByTag(int tag) const {
  auto it = tagIndex_.find(tag);
  return it == tagIndex_.end() ? nullptr : &fields_[it->second];
}

bool operator==(const RecordMeta& lhs, const RecordMeta& rhs) {
  return lhs.fields_ == rhs.fields_;
}

}  // namespace moko
