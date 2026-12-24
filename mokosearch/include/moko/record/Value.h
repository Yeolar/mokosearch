#pragma once

#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

namespace moko {

/// A small JSON-like value used as the document representation.
///
/// It deliberately keeps integers and unsigned integers apart so that every
/// scalar type of the forward-record layout can round-trip exactly. Objects
/// preserve insertion order because decoding returns fields in schema order.
class Value {
 public:
  using Array = std::vector<Value>;
  using Object = std::vector<std::pair<std::string, Value>>;

  enum class Type { Null, Bool, Int, Uint, Double, String, Array, Object };

  Value() = default;
  Value(std::nullptr_t) {}
  Value(bool value) : data_(value) {}

  template <class T,
            std::enable_if_t<std::is_integral_v<T> &&
                                 std::is_signed_v<T> && !std::is_same_v<T, bool>,
                             int> = 0>
  Value(T value) : data_(static_cast<int64_t>(value)) {}

  template <class T,
            std::enable_if_t<std::is_integral_v<T> &&
                                 std::is_unsigned_v<T> &&
                                 !std::is_same_v<T, bool>,
                             int> = 0>
  Value(T value) : data_(static_cast<uint64_t>(value)) {}

  template <class T,
            std::enable_if_t<std::is_floating_point_v<T>, int> = 0>
  Value(T value) : data_(static_cast<double>(value)) {}

  /// A null C string becomes a null Value, mirroring a JSON null.
  Value(const char* value);
  Value(std::string value) : data_(std::move(value)) {}
  Value(std::string_view value) : data_(std::string(value)) {}

  static Value array();
  static Value array(std::initializer_list<Value> values);
  static Value object();
  static Value object(
      std::initializer_list<std::pair<std::string, Value>> values);

  Type type() const;
  const char* typeName() const;

  bool isNull() const;
  bool isBool() const;
  bool isInt() const;
  bool isUint() const;
  bool isDouble() const;
  bool isNumber() const;
  bool isString() const;
  bool isArray() const;
  bool isObject() const;

  bool asBool() const;
  /// Accepts Int, and Uint when it fits into int64_t.
  int64_t asInt() const;
  /// Accepts Uint, and Int when it is non-negative.
  uint64_t asUint() const;
  /// Accepts Int, Uint and Double.
  double asDouble() const;
  const std::string& asString() const;
  std::string& asString();

  Array& asArray();
  const Array& asArray() const;
  Object& asObject();
  const Object& asObject() const;

  /// Length of a String/Array/Object; Null has size 0.
  size_t size() const;
  bool empty() const;

  Value& operator[](size_t index);
  const Value& operator[](size_t index) const;
  /// Inserts or replaces an object member. A Null value becomes an object.
  Value& operator[](std::string_view key);
  const Value& operator[](std::string_view key) const;

  /// Returns nullptr when this is not an object or the key is absent.
  const Value* find(std::string_view key) const;
  Value* find(std::string_view key);

  void push_back(Value value);
  /// Inserts or replaces an object member. A Null value becomes an object.
  void set(std::string_view key, Value value);
  /// Removes an object member; returns false when absent or not an object.
  bool erase(std::string_view key);

  friend bool operator==(const Value& lhs, const Value& rhs);
  friend bool operator!=(const Value& lhs, const Value& rhs) {
    return !(lhs == rhs);
  }

 private:
  [[noreturn]] static void typeError(const char* expected, Type actual);
  [[noreturn]] static void missingKeyError(std::string_view key, Type actual);

  std::variant<std::monostate,
               bool,
               int64_t,
               uint64_t,
               double,
               std::string,
               Array,
               Object>
      data_;
};

}  // namespace moko
