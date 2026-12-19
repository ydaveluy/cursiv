// What this language installs over the generated module, and the two ways to
// obtain a container of it: built here, or registered in a workspace. The
// grammar is not compiled here -- the generated module carries it.

#include "requirements/CoreModule.hpp"

#include <memory>
#include <string>
#include <utility>

#include "cursiv/services/ServiceRegistry.hpp"
#include "cursiv/services/SharedCoreServices.hpp"
#include "cursiv/validation/ValidationRegistry.hpp"
#include "cursiv/workspace/EmptyFileSystemProvider.hpp"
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

std::unique_ptr<RequirementsCoreServices> create_requirements_core_services(
    RequirementsSharedCoreServices& sharedServices, std::string languageId) {
  auto services = cursiv::makeDefaultCoreServices<RequirementsCoreServices>(
      sharedServices, std::move(languageId));
  install_requirements_core_module(*services);
  return services;
}

std::unique_ptr<RequirementsCoreServices> create_tests_core_services(
    RequirementsSharedCoreServices& sharedServices, std::string languageId) {
  auto services = cursiv::makeDefaultCoreServices<RequirementsCoreServices>(
      sharedServices, std::move(languageId));
  install_tests_core_module(*services);
  return services;
}

RequirementsCoreLanguage create_core_services(
    std::unique_ptr<cursiv::FileSystemProvider> files) {
  auto shared = std::make_unique<RequirementsSharedCoreServices>();
  shared->fileSystemProvider =
      files != nullptr ? std::move(files)
                       : std::make_unique<cursiv::EmptyFileSystemProvider>();
  cursiv::installDefaultSharedCoreServices(*shared);
  auto requirements = create_requirements_core_services(*shared);
  auto tests = create_tests_core_services(*shared);
  RequirementsCoreServices& one = *requirements;
  RequirementsCoreServices& other = *tests;
  shared->serviceRegistry->registerServices(std::move(requirements));
  shared->serviceRegistry->registerServices(std::move(tests));
  return {std::move(shared), one, other};
}

void register_core_services(cursiv::SharedCoreServices& sharedServices) {
  auto& shared = dynamic_cast<RequirementsSharedCoreServices&>(sharedServices);
  sharedServices.serviceRegistry->registerServices(
      create_requirements_core_services(shared));
  sharedServices.serviceRegistry->registerServices(
      create_tests_core_services(shared));
}

}  // namespace req
