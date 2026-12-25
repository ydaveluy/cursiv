#pragma once

#include <memory>

#include "cursiv/services/CoreServicesFor.hpp"
#include "cursiv/services/SharedCoreServices.hpp"
#include "requirements/TestCoverage.hpp"
#include "requirements/validation/RequirementsValidator.hpp"
#include "requirements/validation/TestsValidator.hpp"

// Two languages over one rule set, so one shared type and one language type:
// a `.tst` reaches the requirements its `.req` neighbour declares, and it does
// it through the workspace they share.

namespace req {

struct RequirementsSharedCoreServices : virtual cursiv::SharedCoreServices {};

struct RequirementsCoreServices
    : cursiv::CoreServicesFor<RequirementsSharedCoreServices> {
  // Only the requirements language installs coverage and its validator.
  std::unique_ptr<const TestCoverage> coverage;
  std::unique_ptr<const RequirementsValidator> requirementsValidator;
  std::unique_ptr<const TestsValidator> testsValidator;

  using CoreServicesFor::CoreServicesFor;
};

}  // namespace req
