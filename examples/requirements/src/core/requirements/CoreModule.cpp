// What this language installs over the generated module, and the two ways to
// obtain a container of it: built here, or registered in a workspace. The
// grammar is not compiled here -- the generated module carries it.

#include "requirements/CoreModule.hpp"

#include <memory>
#include <utility>

#include "cursiv/services/CoreLanguage.hpp"
#include "cursiv/services/SharedCoreServices.hpp"
#include "cursiv/validation/ValidationRegistry.hpp"
#include "cursiv/workspace/FileSystemProvider.hpp"
#include "requirements/generated/Requirements/Module.hpp"
#include "requirements/generated/Tests/Module.hpp"
#include "requirements/validation/RequirementsValidator.hpp"
#include "requirements/validation/TestsValidator.hpp"

namespace req {

void install_requirements_core_module(RequirementsCoreServices& services) {
  req::generated::Requirements::installGeneratedModule(services);

  services.coverage = std::make_unique<TestCoverage>(services);
  using V = RequirementsValidator;
  services.requirementsValidator = std::make_unique<const V>(services);
  services.validationRegistry
      ->registerChecks<&V::checkRequirementNameContainsANumber,
                       &V::checkRequirementIsCoveredByATest>(
          *services.requirementsValidator);
}

void install_tests_core_module(RequirementsCoreServices& services) {
  req::generated::Tests::installGeneratedModule(services);

  using V = TestsValidator;
  services.testsValidator = std::make_unique<const V>(services);
  services.validationRegistry->registerChecks<
      &V::checkTestNameContainsANumber,
      &V::checkTestReferencesOnlyEnvironmentsAlsoReferencedInSomeRequirement>(
      *services.testsValidator);
}

namespace {

RequirementsCoreServices& register_requirements(
    cursiv::SharedCoreServices& shared) {
  return cursiv::registerLanguage<RequirementsCoreServices,
                                  RequirementsSharedCoreServices,
                                  install_requirements_core_module>(shared);
}
RequirementsCoreServices& register_tests(cursiv::SharedCoreServices& shared) {
  return cursiv::registerLanguage<RequirementsCoreServices,
                                  RequirementsSharedCoreServices,
                                  install_tests_core_module>(shared);
}

}  // namespace

RequirementsCoreLanguage create_core_services(
    std::unique_ptr<cursiv::FileSystemProvider> files) {
  auto shared = std::make_unique<RequirementsSharedCoreServices>();
  shared->fileSystemProvider = std::move(files);
  cursiv::installDefaultSharedCoreServices(*shared);
  auto& requirements = register_requirements(*shared);
  auto& tests = register_tests(*shared);
  return {std::move(shared), requirements, tests};
}

void register_core_services(cursiv::SharedCoreServices& sharedServices) {
  register_requirements(sharedServices);
  register_tests(sharedServices);
}

}  // namespace req
