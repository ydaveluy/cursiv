#pragma once

#include "cursiv/validation/ValidationAcceptor.hpp"
#include "requirements/ast.hpp"

namespace req {

struct RequirementsCoreServices;

class RequirementsValidator final {
 public:
  explicit RequirementsValidator(const RequirementsCoreServices& services)
      : _services(services) {}

  void checkRequirementNameContainsANumber(
      const ast::Requirement& requirement,
      cursiv::ValidationAcceptor& accept) const;
  void checkRequirementIsCoveredByATest(
      const ast::Requirement& requirement,
      cursiv::ValidationAcceptor& accept) const;

 private:
  const RequirementsCoreServices& _services;
};

}  // namespace req
