#pragma once

#include <memory>

#include "cursiv/workspace/FileSystemProvider.hpp"
#include "requirements/CoreServices.hpp"

// The two languages of this example, each with its own module: the rule set is
// shared, the entry rule and the checks are not.

namespace req {

void install_requirements_core_module(RequirementsCoreServices& services);
void install_tests_core_module(RequirementsCoreServices& services);

// Everything in one call: the shared container built over `files` -- none
// meaning no disk under it -- with both languages registered in it.
struct RequirementsCoreLanguage {
  std::unique_ptr<RequirementsSharedCoreServices> shared;
  RequirementsCoreServices& requirements;
  RequirementsCoreServices& tests;
};

RequirementsCoreLanguage create_core_services(
    std::unique_ptr<cursiv::FileSystemProvider> files = nullptr);

// Both, in one call: a binary that served one would refuse half its own
// example -- a `.tst` names the requirements of the `.req` beside it.
void register_core_services(cursiv::SharedCoreServices& sharedServices);

}  // namespace req
