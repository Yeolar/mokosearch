#include "moko/record/Value.h"

#include <cmath>
#include <limits>
#include <stdexcept>

namespace moko {

namespace {

const char* valueTypeName(Value::Type type) {
  switch (type) {
    case Value::Type::Null: return "null";
    case Value::Type::Bool: return "bool";
    case Value::Type::Int: return "int";
    case Value::Type::Uint: return "uint";
    case Value::Type::Double: return "double";
    case Value::Type::String: return "string";
    case Value::Type::Array: return "array";
    case Value::Type::Object: return "object";
  }
  return "unknown";
}

bool equalsDoubleInt(double d, int64_t i) {
  if (!std::isfinite(d) || std::trunc(d) != d) return false;
  if (d < -9223372036854775808.0 || d >= 9223372036854775808.0) return false;
  return static_cast<int64_t>(d) == i;
}

bool equalsDoubleUint(double d, uint64_t u) {
  if (!std::isfinite(d) || std::trunc(d) != d) return false;
  if (d < 0.0 || d >= 18446744073709551616.0) return false;
  return static_cast<uint64_t>(d) == u;
}

bool numericEquals(const Value& lhs, const Value& rhs) {
  const bool li = lhs.isInt();
  const bool lu = lhs.isUint();
  const bool ld = lhs.isDouble();
  const bool ri = rhs.isInt();
  const bool ru = rhs.isUint();
  const bool rd = rhs.isDouble();

  if (li && ri) return lhs.asInt() == rhs.asInt();
  if (lu && ru) return lhs.asUint() == rhs.asUint();
  if (ld && rd) return lhs.asDouble() == rhs.asDouble();
  if (li && ru) {
    return lhs.asInt() >= 0 &&
           static_cast<uint64_t>(lhs.asInt()) == rhs.asUint();
  }
  if (lu && ri) {
    return rhs.asInt() >= 0 &&
           lhs.asUint() == static_cast<uint64_t>(rhs.asInt());
  }
  if (ld && ri) return equalsDoubleInt(lhs.asDouble(), rhs.asInt());
  if (rd && li) return equalsDoubleInt(rhs.asDouble(), lhs.asInt());
  if (ld && ru) return equalsDoubleUint(lhs.asDouble(), rhs.asUint());
  if (rd && lu) return equalsDoubleUint(rhs.asDouble(), lhs.asUint());
  return false;
}

}  // namespace

Value::Value(const char* value) {
  if (value != nullptr) data_ = std::string(value);
}

Value Value::array() {
  Value value;
  value.data_ = Array{};
  return value;
}

Value Value::array(std::initializer_list<Value> values) {
  Value value = array();
  value.asArray().assign(values.begin(), values.end());
  return value;
}

Value Value::object() {
  Value value;
  value.data_ = Object{};
  return value;
}

Value Value::object(
    std::initializer_list<std::pair<std::string, Value>> values) {
  Value value = object();
  for (const auto& item : values) {
    value.set(item.first, item.second);
  }
  return value;
}

Value::Type Value::type() const {
  switch (data_.index()) {
    case 0: return Type::Null;
    case 1: return Type::Bool;
    case 2: return Type::Int;
    case 3: return Type::Uint;
    case 4: return Type::Double;
    case 5: return Type::String;
    case 6: return Type::Array;
    case 7: return Type::Object;
    default: return Type::Null;
  }
}

const char* Value::typeName() const { return valueTypeName(type()); }

bool Value::isNull() const { return std::holds_alternative<std::monostate>(data_); }
bool Value::isBool() const { return std::holds_alternative<bool>(data_); }
bool Value::isInt() const { return std::holds_alternative<int64_t>(data_); }
bool Value::isUint() const { return std::holds_alternative<uint64_t>(data_); }
bool Value::isDouble() const { return std::holds_alternative<double>(data_); }
bool Value::isNumber() const { return isInt() || isUint() || isDouble(); }
bool Value::isString() const { return std::holds_alternative<std::string>(data_); }
bool Value::isArray() const { return std::holds_alternative<Array>(data_); }
bool Value::isObject() const { return std::holds_alternative<Object>(data_); }

void Value::typeError(const char* expected, Type actual) {
  throw std::runtime_error(std::string("moko::Value: expected ") + expected +
                           ", got " + valueTypeName(actual));
}

void Value::missingKeyError(std::string_view key, Type actual) {
  throw std::out_of_range("moko::Value: missing key '" + std::string(key) +
                          "' in " + valueTypeName(actual));
}

bool Value::asBool() const {
  if (const auto* value = std::get_if<bool>(&data_)) return *value;
  typeError("bool", type());
}

int64_t Value::asInt() const {
  if (const auto* value = std::get_if<int64_t>(&data_)) return *value;
  if (const auto* value = std::get_if<uint64_t>(&data_)) {
    if (*value <= static_cast<uint64_t>(std::numeric_limits<int64_t>::max())) {
      return static_cast<int64_t>(*value);
    }
    throw std::out_of_range("moko::Value: uint value out of int64 range");
  }
  typeError("int", type());
}

uint64_t Value::asUint() const {
  if (const auto* value = std::get_if<uint64_t>(&data_)) return *value;
  if (const auto* value = std::get_if<int64_t>(&data_)) {
    if (*value >= 0) return static_cast<uint64_t>(*value);
    throw std::out_of_range("moko::Value: negative int value as uint");
  }
  typeError("uint", type());
}

double Value::asDouble() const {
  if (const auto* value = std::get_if<double>(&data_)) return *value;
  if (const auto* value = std::get_if<int64_t>(&data_)) {
    return static_cast<double>(*value);
  }
  if (const auto* value = std::get_if<uint64_t>(&data_)) {
    return static_cast<double>(*value);
  }
  typeError("double", type());
}

const std::string& Value::asString() const {
  if (const auto* value = std::get_if<std::string>(&data_)) return *value;
  typeError("string", type());
}

std::string& Value::asString() {
  if (auto* value = std::get_if<std::string>(&data_)) return *value;
  typeError("string", type());
}

Value::Array& Value::asArray() {
  if (auto* value = std::get_if<Array>(&data_)) return *value;
  typeError("array", type());
}

const Value::Array& Value::asArray() const {
  if (const auto* value = std::get_if<Array>(&data_)) return *value;
  typeError("array", type());
}

Value::Object& Value::asObject() {
  if (auto* value = std::get_if<Object>(&data_)) return *value;
  typeError("object", type());
}

const Value::Object& Value::asObject() const {
  if (const auto* value = std::get_if<Object>(&data_)) return *value;
  typeError("object", type());
}

size_t Value::size() const {
  switch (type()) {
    case Type::Null: return 0;
    case Type::String: return asString().size();
    case Type::Array: return asArray().size();
    case Type::Object: return asObject().size();
    default: typeError("string/array/object", type());
  }
}

bool Value::empty() const { return size() == 0; }

Value& Value::operator[](size_t index) {
  Array& values = asArray();
  if (index >= values.size()) {
    throw std::out_of_range("moko::Value: array index out of range");
  }
  return values[index];
}

const Value& Value::operator[](size_t index) const {
  const Array& values = asArray();
  if (index >= values.size()) {
    throw std::out_of_range("moko::Value: array index out of range");
  }
  return values[index];
}

Value& Value::operator[](std::string_view key) {
  if (isNull()) data_ = Object{};
  Object& members = asObject();
  for (auto& item : members) {
    if (item.first == key) return item.second;
  }
  members.emplace_back(std::string(key), Value());
  return members.back().second;
}

const Value& Value::operator[](std::string_view key) const {
  if (!isObject()) typeError("object", type());
  if (const Value* value = find(key)) return *value;
  missingKeyError(key, type());
}

const Value* Value::find(std::string_view key) const {
  if (!isObject()) return nullptr;
  for (const auto& item : asObject()) {
    if (item.first == key) return &item.second;
  }
  return nullptr;
}

Value* Value::find(std::string_view key) {
  if (!isObject()) return nullptr;
  for (auto& item : asObject()) {
    if (item.first == key) return &item.second;
  }
  return nullptr;
}

void Value::push_back(Value value) { asArray().push_back(std::move(value)); }

void Value::set(std::string_view key, Value value) {
  if (isNull()) data_ = Object{};
  Object& members = asObject();
  for (auto& item : members) {
    if (item.first == key) {
      item.second = std::move(value);
      return;
    }
  }
  members.emplace_back(std::string(key), std::move(value));
}

bool Value::erase(std::string_view key) {
  if (!isObject()) return false;
  Object& members = asObject();
  for (auto it = members.begin(); it != members.end(); ++it) {
    if (it->first == key) {
      members.erase(it);
      return true;
    }
  }
  return false;
}

bool operator==(const Value& lhs, const Value& rhs) {
  const Value::Type lt = lhs.type();
  const Value::Type rt = rhs.type();

  if (lt == Value::Type::Null || rt == Value::Type::Null) return lt == rt;

  if (lhs.isNumber() && rhs.isNumber()) return numericEquals(lhs, rhs);

  if (lt != rt) return false;

  switch (lt) {
    case Value::Type::Bool:
      return lhs.asBool() == rhs.asBool();
    case Value::Type::String:
      return lhs.asString() == rhs.asString();
    case Value::Type::Array: {
      const Value::Array& a = lhs.asArray();
      const Value::Array& b = rhs.asArray();
      if (a.size() != b.size()) return false;
      for (size_t i = 0; i < a.size(); ++i) {
        if (!(a[i] == b[i])) return false;
      }
      return true;
    }
    case Value::Type::Object: {
      const Value::Object& a = lhs.asObject();
      const Value::Object& b = rhs.asObject();
      if (a.size() != b.size()) return false;
      for (const auto& item : a) {
        const Value* other = rhs.find(item.first);
        if (other == nullptr || !(item.second == *other)) return false;
      }
      return true;
    }
    default:
      break;
  }
  return false;
}

}  // namespace moko
