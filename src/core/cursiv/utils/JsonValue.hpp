#pragma once

#include <concepts>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace cursiv {

class JsonValue;
struct JsonMember;

// A text that is not JSON, or a value of another type than the one asked for.
class JsonError : public std::runtime_error {
 public:
  using std::runtime_error::runtime_error;
};

// The members of a JSON object, in the order they were added. A lookup reads
// them one by one.
class JsonObject {
 public:
  JsonObject() noexcept;
  JsonObject(std::initializer_list<JsonMember> members);
  JsonObject(const JsonObject&);
  JsonObject(JsonObject&&) noexcept;
  JsonObject& operator=(JsonObject other) noexcept;
  ~JsonObject();

  [[nodiscard]] std::size_t size() const noexcept;
  [[nodiscard]] bool empty() const noexcept { return size() == 0; }
  void reserve(std::size_t size);

  [[nodiscard]] JsonMember* begin() noexcept;
  [[nodiscard]] JsonMember* end() noexcept;
  [[nodiscard]] const JsonMember* begin() const noexcept;
  [[nodiscard]] const JsonMember* end() const noexcept;

  // Null for a missing key.
  [[nodiscard]] const JsonValue* find(std::string_view key) const noexcept;
  [[nodiscard]] JsonValue* find(std::string_view key) noexcept;
  [[nodiscard]] bool contains(std::string_view key) const noexcept {
    return find(key) != nullptr;
  }
  // Throws a `JsonError` for a missing key.
  [[nodiscard]] const JsonValue& at(std::string_view key) const;
  [[nodiscard]] JsonValue& at(std::string_view key);
  // Adds a null for a missing key.
  [[nodiscard]] JsonValue& operator[](std::string_view key);
  // Adds a member without looking for its key.
  JsonValue& append(std::string key, JsonValue value);

  // The order of the members does not count.
  [[nodiscard]] bool operator==(const JsonObject& other) const noexcept;

 private:
  std::vector<JsonMember> _members;
};

// An owned JSON value.
class JsonValue {
 public:
  using Array = std::vector<JsonValue>;
  using Object = JsonObject;

  JsonValue() noexcept = default;
  explicit(false) JsonValue(std::nullptr_t) noexcept {}
  // A template, so that a pointer does not become a boolean. An integer that
  // 64 signed bits cannot hold becomes a double.
  template <std::integral T>
  explicit(false) JsonValue(T value) noexcept {
    if constexpr (std::same_as<T, bool>)
      _value = value;
    else if (std::in_range<std::int64_t>(value))
      _value = static_cast<std::int64_t>(value);
    else
      _value = static_cast<double>(value);
  }
  explicit(false) JsonValue(double value) noexcept : _value(value) {}
  explicit(false) JsonValue(std::string value) noexcept
      : _value(std::move(value)) {}
  explicit(false) JsonValue(std::string_view value)
      : _value(std::string(value)) {}
  explicit(false) JsonValue(const char* value) : _value(std::string(value)) {}
  explicit(false) JsonValue(Array value) noexcept : _value(std::move(value)) {}
  explicit(false) JsonValue(Object value) noexcept : _value(std::move(value)) {}
  JsonValue(const JsonValue&) = default;
  JsonValue(JsonValue&&) noexcept = default;
  // By value: a value can be replaced by one it holds.
  JsonValue& operator=(JsonValue value) noexcept {
    _value = std::move(value._value);
    return *this;
  }
  ~JsonValue() = default;

  // Reads one JSON text. Throws a `JsonError` that names the offset it
  // stopped at.
  [[nodiscard]] static JsonValue parse(std::string_view text);
  // The value as JSON text, without spaces.
  [[nodiscard]] std::string toJsonString() const;

  [[nodiscard]] bool isNull() const noexcept {
    return std::holds_alternative<std::nullptr_t>(_value);
  }
  [[nodiscard]] bool isBoolean() const noexcept {
    return std::holds_alternative<bool>(_value);
  }
  [[nodiscard]] bool isInteger() const noexcept {
    return std::holds_alternative<std::int64_t>(_value);
  }
  [[nodiscard]] bool isNumber() const noexcept {
    return isInteger() || std::holds_alternative<double>(_value);
  }
  [[nodiscard]] bool isString() const noexcept {
    return std::holds_alternative<std::string>(_value);
  }
  [[nodiscard]] bool isArray() const noexcept {
    return std::holds_alternative<Array>(_value);
  }
  [[nodiscard]] bool isObject() const noexcept {
    return std::holds_alternative<Object>(_value);
  }

  // Each throws a `JsonError` when the value is of another type.
  [[nodiscard]] bool boolean() const;
  [[nodiscard]] std::int64_t integer() const;
  [[nodiscard]] double number() const;
  [[nodiscard]] const std::string& string() const;
  [[nodiscard]] std::string& string();
  [[nodiscard]] const Array& array() const;
  [[nodiscard]] Array& array();
  [[nodiscard]] const Object& object() const;
  [[nodiscard]] Object& object();

  // Null for a missing key or a value that is not an object.
  [[nodiscard]] const JsonValue* field(std::string_view key) const noexcept {
    const auto* object = std::get_if<Object>(&_value);
    return object ? object->find(key) : nullptr;
  }

  // Numbers compare by value: 1 is 1.0.
  [[nodiscard]] bool operator==(const JsonValue& other) const noexcept;

 private:
  class Parser;

  std::variant<std::nullptr_t, bool, std::int64_t, double, std::string, Array,
               Object>
      _value;
};

struct JsonMember {
  std::string key;
  JsonValue value;
};

inline std::size_t JsonObject::size() const noexcept { return _members.size(); }
inline JsonMember* JsonObject::begin() noexcept { return _members.data(); }
inline JsonMember* JsonObject::end() noexcept { return begin() + size(); }
inline const JsonMember* JsonObject::begin() const noexcept {
  return _members.data();
}
inline const JsonMember* JsonObject::end() const noexcept {
  return begin() + size();
}

}  // namespace cursiv
