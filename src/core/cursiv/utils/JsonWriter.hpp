#pragma once

#include <concepts>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string_view>

namespace cursiv {
class JsonValue;
}  // namespace cursiv

namespace cursiv::detail {

// Writes JSON text without spaces:
//
//   const auto object = writer.begin();
//   writer.key("lines");
//   const auto lines = writer.begin();
//   writer.element();
//   writer.write(1);
//   writer.endArray(lines);
//   writer.endObject(object);
//
// A string is written as UTF-8, each ill-formed part as U+FFFD, and a number
// JSON cannot spell as null.
class JsonWriter {
 public:
  // The text follows `headroom` bytes left free for a header.
  explicit JsonWriter(std::size_t headroom = 0)
      : _headroom(headroom),
        _buffer(std::make_unique_for_overwrite<char[]>(headroom + kFirstSize)),
        _next(_buffer.get() + headroom),
        _end(_next + kFirstSize) {}

  [[nodiscard]] std::string_view text() const noexcept {
    return {_buffer.get() + _headroom, _next};
  }
  // The headroom, which ends where the text starts.
  [[nodiscard]] char* headroom() noexcept { return _buffer.get(); }

  // Where an object or an array starts, for the call that ends it. Each member
  // or element puts a comma first; the opening bracket replaces the first one.
  [[nodiscard]] std::size_t begin() const noexcept {
    return static_cast<std::size_t>(_next - _buffer.get());
  }
  void endObject(std::size_t start) { end(start, '{', '}'); }
  void endArray(std::size_t start) { end(start, '[', ']'); }

  void key(std::string_view key) {
    element();
    write(key);
    put(':');
  }
  // A key with nothing to escape.
  void plainKey(std::string_view key) {
    char* const out = room(key.size() + 4);
    out[0] = ',';
    out[1] = '"';
    key.copy(out + 2, key.size());
    out[key.size() + 2] = '"';
    out[key.size() + 3] = ':';
    _next = out + key.size() + 4;
  }
  void element() { put(','); }

  void write(std::nullptr_t) { put("null"); }
  template <std::integral T>
  void write(T value) {
    if constexpr (std::same_as<T, bool>) {
      put(value ? std::string_view("true") : std::string_view("false"));
    } else {
      char* out = room(24);
      auto digits = static_cast<std::uint64_t>(value);
      if (value < 0) {
        *out++ = '-';
        digits = 0 - digits;
      }
      if (digits < 100) {
        // The last digit goes over a leading zero.
        *out = static_cast<char>('0' + digits / 10);
        out += digits >= 10;
        *out++ = static_cast<char>('0' + digits % 10);
      } else {
        out = write_digits(out, digits);
      }
      _next = out;
    }
  }
  void write(double value);
  void write(std::string_view value);
  // Not for what converts to a value.
  template <std::same_as<JsonValue> T>
  void write(const T& value) {
    write_value(value);
  }

 private:
  // Where the next `count` bytes go.
  [[nodiscard]] char* room(std::size_t count) {
    if (static_cast<std::size_t>(_end - _next) < count) grow(count);
    return _next;
  }
  void put(char c) {
    *room(1) = c;
    ++_next;
  }
  void put(std::string_view text) {
    _next += text.copy(room(text.size()), text.size());
  }
  void end(std::size_t start, char open, char close) {
    if (begin() == start) put(open);
    _buffer[start] = open;
    put(close);
  }
  // Writes a natural number, and returns where it ends.
  static char* write_digits(char* out, std::uint64_t value);
  void grow(std::size_t count);
  void write_value(const JsonValue& value);

  static constexpr std::size_t kFirstSize = 256;

  std::size_t _headroom;
  std::unique_ptr<char[]> _buffer;
  char* _next;
  char* _end;
};

}  // namespace cursiv::detail
