// One text, built with its checks run.
#pragma once

#include <source_location>
#include <string>

#include "cursiv/ParseHelperOptions.hpp"
#include "cursiv/ValidationResult.hpp"

namespace cursiv {
struct CoreServices;
}  // namespace cursiv

namespace cursiv::test {

struct ValidationHelperOptions {
  ParseHelperOptions parseOptions{};

  // Whether a syntax error is a failure of the helper rather than a finding.
  bool failOnParsingErrors = false;
};

[[nodiscard]] ValidationResult validationHelper(
    const CoreServices& services, std::string text,
    const ValidationHelperOptions& options = {},
    const std::source_location& at = std::source_location::current());

}  // namespace cursiv::test
