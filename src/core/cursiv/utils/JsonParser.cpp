#include <algorithm>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

#include "cursiv/text/scalar_at.hpp"
#include "cursiv/utils/JsonString.hpp"
#include "cursiv/utils/JsonValue.hpp"

namespace cursiv {
namespace {

bool is_digit(char c) { return c >= '0' && c <= '9'; }

bool is_word(char c) {
  return is_digit(c) || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

// What the letter of an escape stands for, or a null character.
char unescaped(char letter) {
  if (letter == 'n') return '\n';
  if (letter == 't') return '\t';
  if (letter == 'r') return '\r';
  if (letter == 'b') return '\b';
  if (letter == 'f') return '\f';
  return letter == '"' || letter == '\\' || letter == '/' ? letter : '\0';
}

}  // namespace

class JsonValue::Parser {
 public:
  explicit Parser(std::string_view text)
      : _begin(text.data()), _end(_begin + text.size()), _at(_begin) {}

  JsonValue parse() {
    JsonValue value;
    parseValue(value, 0);
    skipSpace();
    if (_at != _end) fail("Trailing characters", _at);
    return value;
  }

 private:
  // Reading, writing and destroying a value recurse.
  static constexpr int kMaxDepth = 512;
  // An object or an array has room for these before it grows.
  static constexpr std::size_t kFirstItems = 4;

  [[noreturn]] void fail(std::string_view what, const char* at) const {
    throw JsonError(std::string(what) + " at offset " +
                    std::to_string(at - _begin));
  }
  // Fails on the text from `start` to `end`, which the error shows.
  [[noreturn]] void fail(std::string_view what, const char* start,
                         const char* end) const {
    fail(std::string(what) + " '" + std::string(start, end) + '\'', start);
  }

  // The next character, or at the end a null one, which no rule accepts.
  [[nodiscard]] char peek() const { return _at == _end ? '\0' : *_at; }

  bool take(char c) {
    if (peek() != c || _at == _end) return false;
    ++_at;
    return true;
  }

  void skipSpace() {
    while (_at != _end &&
           (*_at == ' ' || *_at == '\n' || *_at == '\r' || *_at == '\t'))
      ++_at;
  }

  // The next character after spaces, which must exist.
  char next() {
    skipSpace();
    if (_at == _end) fail("Unexpected end of input", _at);
    return *_at;
  }

  // Reads a value into `value`, which is null.
  void parseValue(JsonValue& value, int depth) {
    const char c = next();
    if (c == '"') {
      parseString(value._value.emplace<std::string>());
    } else if (c == '-' || is_digit(c)) {
      parseNumber(value);
    } else if (c == '{') {
      auto& object = value._value.emplace<Object>();
      object.reserve(kFirstItems);
      parseItems('}', depth, [&] {
        if (next() != '"') fail("Expected string", _at);
        object.append({}, {});
        auto& [key, member] = object.end()[-1];
        parseString(key);
        skipSpace();
        if (!take(':')) fail("Expected ':'", _at);
        parseValue(member, depth + 1);
      });
    } else if (c == '[') {
      auto& array = value._value.emplace<Array>();
      array.reserve(kFirstItems);
      parseItems(']', depth,
                 [&] { parseValue(array.emplace_back(), depth + 1); });
    } else {
      parseLiteral(value);
    }
  }

  // The items between the brackets of an object or an array.
  template <class Item>
  void parseItems(char close, int depth, Item item) {
    ++_at;
    if (depth == kMaxDepth) fail("Maximum JSON nesting depth exceeded", _at);
    if (next() == close) {
      ++_at;
      return;
    }
    for (;;) {
      item();
      next();
      if (take(close)) return;
      const char* const comma = _at;
      if (!take(',')) fail("Expected ','", comma);
      if (next() == close) fail("Trailing ','", comma);
    }
  }

  // The next characters that a string holds as they are.
  std::string_view parsePlain() {
    const char* const start = _at;
    for (int plain = 8; plain == 8 && _end - _at >= 8; _at += plain)
      plain = detail::json_special_byte<false>(_at);
    while (_at != _end && !detail::json_special<false>(*_at)) ++_at;
    return {start, _at};
  }

  void parseString(std::string& text) {
    const char* const quote = _at++;
    text = parsePlain();
    while (!take('"')) {
      if (_at == _end || *_at == '\n') fail("Unmatched '\"'", quote);
      if (*_at != '\\') fail("Unescaped control character", _at);
      parseEscape(text);
      text += parsePlain();
    }
  }

  void parseEscape(std::string& text) {
    const char* const start = _at++;
    if (const char c = unescaped(peek())) {
      text += c;
      ++_at;
      return;
    }
    std::uint32_t unit = 0;
    if (!parseUnit(unit)) {
      const char* const end =
          start + std::min<std::ptrdiff_t>(peek() == 'u' ? 6 : 2, _end - start);
      fail("Invalid escape sequence", start, std::find(start, end, '"'));
    }
    // A surrogate that has no pair is no character: U+FFFD.
    if (unit >= 0xD800 && unit < 0xE000) {
      const char* const after = _at;
      std::uint32_t low = 0;
      if (unit < 0xDC00 && take('\\') && parseUnit(low) && low >= 0xDC00 &&
          low < 0xE000) {
        unit = 0x10000 + ((unit - 0xD800) << 10) + (low - 0xDC00);
      } else {
        _at = after;
        unit = 0xFFFD;
      }
    }
    appendScalar(text, unit);
  }

  // Reads `u` and its four digits, or nothing.
  bool parseUnit(std::uint32_t& unit) {
    if (_end - _at < 5 || *_at != 'u') return false;
    const auto [end, error] = std::from_chars(_at + 1, _at + 5, unit, 16);
    if (error != std::errc{} || end != _at + 5) return false;
    _at = end;
    return true;
  }

  void parseNumber(JsonValue& value) {
    const char* const start = _at;
    const auto digits = [&] {
      const char* const first = _at;
      while (is_digit(peek())) ++_at;
      return _at - first;
    };
    take('-');
    const bool zero = peek() == '0';
    const auto whole = digits();
    bool valid = whole == 1 || (whole > 1 && !zero);
    bool integer = true;
    if (take('.')) {
      integer = false;
      valid = digits() > 0 && valid;
    }
    if (take('e') || take('E')) {
      integer = false;
      if (!take('+')) take('-');
      valid = digits() > 0 && valid;
    }
    const auto more = [](char c) {
      return is_word(c) || c == '.' || c == '+' || c == '-';
    };
    for (; more(peek()); ++_at) valid = false;
    if (std::int64_t number = 0;
        valid && integer &&
        std::from_chars(start, _at, number).ec == std::errc{}) {
      value._value = number;
      return;
    }
    double number = 0;
    if (!valid || std::from_chars(start, _at, number).ec != std::errc{})
      fail("Invalid number value", start, _at);
    value._value = number;
  }

  void parseLiteral(JsonValue& value) {
    const char* const start = _at;
    while (is_word(peek())) ++_at;
    const std::string_view word(start, _at);
    if (word == "true")
      value._value = true;
    else if (word == "false")
      value._value = false;
    else if (word != "null")
      fail("Unexpected", start, word.empty() ? start + 1 : _at);
  }

  const char* const _begin;
  const char* const _end;
  const char* _at;
};

JsonValue JsonValue::parse(std::string_view text) {
  return Parser(text).parse();
}

}  // namespace cursiv
