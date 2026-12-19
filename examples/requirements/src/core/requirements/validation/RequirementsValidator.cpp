#include "requirements/validation/RequirementsValidator.hpp"

#include <algorithm>
#include <cctype>
#include <string>
#include <string_view>

#include "requirements/CoreServices.hpp"

namespace req {

namespace {

bool has_digit(std::string_view value) {
  return std::ranges::any_of(
      value, [](unsigned char c) { return std::isdigit(c) != 0; });
}

std::string requirement_message(std::string_view prefix, std::string_view name,
                                std::string_view suffix) {
  std::string message;
  message.reserve(prefix.size() + name.size() + suffix.size());
  message.append(prefix);
  message.append(name);
  message.append(suffix);
  return message;
}

}  // namespace

void RequirementsValidator::checkRequirementNameContainsANumber(
    const ast::Requirement& requirement,
    cursiv::ValidationAcceptor& accept) const {
  if (!has_digit(requirement.name))
    accept
        .warning(requirement,
                 requirement_message("Requirement name ", requirement.name,
                                     " should contain a number."))
        .property<&ast::Requirement::name>();
}

void RequirementsValidator::checkRequirementIsCoveredByATest(
    const ast::Requirement& requirement,
    cursiv::ValidationAcceptor& accept) const {
  if (!_services.coverage->covers(requirement))
    accept.warning(requirement,
                   requirement_message("Requirement ", requirement.name,
                                       " not covered by a test."));
}

}  // namespace req
