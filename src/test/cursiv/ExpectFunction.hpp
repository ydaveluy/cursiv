// Where every check of this module reports: the helpers compare, the hook
// decides what a mismatch means, so they work under any test framework.
#pragma once

#include <functional>
#include <source_location>
#include <span>
#include <string>
#include <string_view>

#include "cursiv/utils/FunctionRef.hpp"

namespace cursiv::test {

// The two sides as printed text, the message, and the line of the check.
using ExpectFunction = std::function<void(
    std::string_view actual, std::string_view expected,
    std::string_view message, const std::source_location& at)>;

// An empty function restores the default, which throws `ExpectationError`.
void setExpectFunction(ExpectFunction expectFunction);

void expectedFunction(
    std::string_view actual, std::string_view expected,
    std::string_view message = {},
    const std::source_location& at = std::source_location::current());

namespace detail {

// `file:line: message: expected 'x' but received 'y'`.
[[nodiscard]] std::string mismatch(std::string_view actual,
                                   std::string_view expected,
                                   std::string_view message,
                                   const std::source_location& at);

// Runs one check. A check that cannot be made, for a marker or a provider that
// is missing, is reported to the hook like a mismatch.
void run_check(const std::source_location& at, FunctionRef<void()> check);

// Two lists, item by item. Lists of different lengths always fail, with
// `lengthMessage`: each side is shown with its items quoted, so two different
// lists never read the same.
void expectedItems(std::span<const std::string> actual,
                   std::span<const std::string> expected,
                   std::string_view lengthMessage,
                   const std::source_location& at);

}  // namespace detail

}  // namespace cursiv::test
