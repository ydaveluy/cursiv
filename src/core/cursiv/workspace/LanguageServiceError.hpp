#pragma once

#include <exception>
#include <new>
#include <stdexcept>
#include <string>
#include <string_view>

#include "cursiv/utils/Cancellation.hpp"

namespace cursiv::detail {

// What an exception says of itself, for a report.
inline std::string what_of(const std::exception_ptr& failure) noexcept {
  try {
    try {
      std::rethrow_exception(failure);
    } catch (const std::exception& thrown) {
      return thrown.what();
    } catch (...) {  // NOLINT(bugprone-empty-catch): the answer below says it
    }
    return "unknown exception";
  } catch (...) {  // NOLINT(bugprone-empty-catch): nothing left to say it with
    return {};
  }
}

// Only failures of a document's language service can be isolated by the
// builder.
struct LanguageServiceError : std::runtime_error {
  using std::runtime_error::runtime_error;
};

template <class Call>
decltype(auto) language_call(std::string_view operation, Call&& call) {
  try {
    return call();
  } catch (const OperationCancelled&) {
    throw;
  } catch (const std::bad_alloc&) {
    throw;
  } catch (...) {
    throw LanguageServiceError(std::string(operation) +
                               " failed: " + what_of(std::current_exception()));
  }
}

}  // namespace cursiv::detail
