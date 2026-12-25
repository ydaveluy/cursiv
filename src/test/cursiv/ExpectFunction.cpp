#include "cursiv/ExpectFunction.hpp"

#include <cstddef>
#include <source_location>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include "cursiv/ExpectationError.hpp"

namespace cursiv::test {

namespace {

// What a verdict throws, from the default hook or an installed one.
struct Mismatch final : ExpectationError {
  using ExpectationError::ExpectationError;
};

// The installed hook, one per process: a harness sets it once, before any
// check runs.
ExpectFunction& hook() {
  static ExpectFunction installed;
  return installed;
}

// Each item quoted, its quotes and backslashes escaped: `["a, b"]` is not
// `["a", "b"]`.
std::string listed(std::span<const std::string> items) {
  std::string out = "[";
  for (std::size_t at = 0; at < items.size(); ++at) {
    if (at != 0) out += ", ";
    out += '"';
    for (const char c : items[at]) {
      if (c == '"' || c == '\\') out += '\\';
      out += c;
    }
    out += '"';
  }
  out += ']';
  return out;
}

}  // namespace

void setExpectFunction(ExpectFunction expectFunction) {
  hook() = std::move(expectFunction);
}

void expectedFunction(std::string_view actual, std::string_view expected,
                      std::string_view message,
                      const std::source_location& at) {
  if (!hook()) {
    if (actual != expected)
      throw Mismatch(detail::mismatch(actual, expected, message, at));
    return;
  }
  try {
    hook()(actual, expected, message, at);
  } catch (const ExpectationError& error) {
    throw Mismatch(error.what());
  }
}

std::string detail::mismatch(std::string_view actual, std::string_view expected,
                             std::string_view message,
                             const std::source_location& at) {
  std::string line(at.file_name());
  line += ':' + std::to_string(at.line()) + ": ";
  if (!message.empty()) line.append(message).append(": ");
  line.append("expected '").append(expected);
  line.append("' but received '").append(actual).append("'");
  return line;
}

void detail::run_check(const std::source_location& at,
                       FunctionRef<void()> check) {
  try {
    check();
  } catch (const Mismatch&) {
    throw;
  } catch (const ExpectationError& error) {
    expectedFunction("not checked", "checked", error.what(), at);
  }
}

void detail::expectedItems(std::span<const std::string> actual,
                           std::span<const std::string> expected,
                           std::string_view lengthMessage,
                           const std::source_location& at) {
  if (actual.size() != expected.size()) {
    expectedFunction(listed(actual), listed(expected), lengthMessage, at);
    return;
  }
  for (std::size_t i = 0; i < actual.size(); ++i)
    expectedFunction(actual[i], expected[i], {}, at);
}

}  // namespace cursiv::test
