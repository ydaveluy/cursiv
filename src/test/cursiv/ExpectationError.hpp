// What a failed expectation throws when no harness installed its own hook.
#pragma once

#include <stdexcept>
#include <string>
#include <string_view>

namespace cursiv::test {

class ExpectationError : public std::logic_error {
 public:
  using std::logic_error::logic_error;
};

namespace detail {

// The provider a check needs. A language without it fails the check.
template <class Provider>
const auto& required(const Provider& provider, std::string_view name) {
  if (!provider)
    throw ExpectationError("missing " + std::string(name) + " provider");
  return *provider;
}

}  // namespace detail

}  // namespace cursiv::test
