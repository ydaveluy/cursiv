#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <variant>
#include <vector>

// An owned JSON value for diagnostic payloads. `toJsonString` sorts keys,
// uses the classic locale for numbers and replaces ill-formed UTF-8 with
// U+FFFD.

#include "cursiv/utils/TransparentStringHash.hpp"

namespace cursiv {

class JsonValue {
 public:
  struct SerializationOptions {
    bool pretty = true;
    std::size_t indentSize = 2;
  };

  using Array = std::vector<JsonValue>;
  // Keys are UTF-8: two keys that differ only in ill-formed bytes come out with
  // the same name.
  using Object =
      std::unordered_map<std::string, JsonValue, detail::TransparentStringHash,
                         std::equal_to<>>;
  using Storage = std::variant<std::nullptr_t, bool, std::int64_t, double,
                               std::string, Array, Object>;

  JsonValue() noexcept;
  explicit(false) JsonValue(std::nullptr_t) noexcept;
  explicit(false) JsonValue(bool value) noexcept;
  explicit(false) JsonValue(int value) noexcept;
  explicit(false) JsonValue(std::int64_t value) noexcept;
  explicit(false) JsonValue(double value) noexcept;
  explicit(false) JsonValue(std::string value) noexcept;
  explicit(false) JsonValue(std::string_view value);
  explicit(false) JsonValue(const char* value);
  explicit(false) JsonValue(Array value) noexcept;
  explicit(false) JsonValue(Object value) noexcept;
  JsonValue(const JsonValue&) = default;
  JsonValue(JsonValue&&) noexcept = default;
  JsonValue& operator=(JsonValue value) noexcept;

  [[nodiscard]] bool isNull() const noexcept;
  [[nodiscard]] bool isBoolean() const noexcept;
  [[nodiscard]] bool isInteger() const noexcept;
  [[nodiscard]] bool isNumber() const noexcept;
  [[nodiscard]] bool isString() const noexcept;
  [[nodiscard]] bool isArray() const noexcept;
  [[nodiscard]] bool isObject() const noexcept;

  // Returns null for a missing key or a non-object.
  [[nodiscard]] const JsonValue* field(std::string_view key) const {
    const auto* values = std::get_if<Object>(&_value);
    if (!values) return nullptr;
    const auto it = values->find(key);
    return it == values->end() ? nullptr : &it->second;
  }

  // Precondition on each: the value holds that alternative.
  [[nodiscard]] bool boolean() const;
  [[nodiscard]] std::int64_t integer() const;
  [[nodiscard]] double number() const;
  [[nodiscard]] const std::string& string() const;
  [[nodiscard]] const Array& array() const;
  [[nodiscard]] Array& array();
  [[nodiscard]] const Object& object() const;
  [[nodiscard]] Object& object();

  [[nodiscard]] std::string toJsonString() const;
  [[nodiscard]] std::string toJsonString(const SerializationOptions&) const;

 private:
  Storage _value;
};

}  // namespace cursiv
