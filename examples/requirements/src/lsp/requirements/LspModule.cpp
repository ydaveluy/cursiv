#include "requirements/LspModule.hpp"

#include <memory>
#include <utility>

#include "cursiv/semantic/GrammarSemanticTokenProvider.hpp"
#include "cursiv/services/LspLanguage.hpp"
#include "cursiv/services/SharedCoreServices.hpp"
#include "cursiv/services/SharedLspServices.hpp"
#include "cursiv/workspace/FileSystemProvider.hpp"
#include "requirements/CoreModule.hpp"
#include "requirements/RequirementsFormatter.hpp"

namespace req {

namespace {

// Each language has its own formatter: one container type serves both grammars.
template <class Formatter>
void install_lsp_module(RequirementsServices& services) {
  services.semanticTokenProvider =
      std::make_unique<const cursiv::GrammarSemanticTokenProvider>(services);
  services.formatter = std::make_unique<const Formatter>(services);
}

RequirementsServices& register_requirements(
    cursiv::SharedCoreServices& shared) {
  return cursiv::registerLspLanguage<RequirementsServices,
                                     RequirementsSharedServices,
                                     install_requirements_core_module,
                                     install_lsp_module<RequirementsFormatter>>(
      shared);
}
RequirementsServices& register_tests(cursiv::SharedCoreServices& shared) {
  return cursiv::registerLspLanguage<
      RequirementsServices, RequirementsSharedServices,
      install_tests_core_module, install_lsp_module<TestsFormatter>>(shared);
}

}  // namespace

RequirementsLanguage create_lsp_services(
    std::unique_ptr<cursiv::FileSystemProvider> files) {
  auto shared = std::make_unique<RequirementsSharedServices>();
  shared->fileSystemProvider = std::move(files);
  cursiv::installDefaultSharedLspServices(*shared);
  auto& requirements = register_requirements(*shared);
  auto& tests = register_tests(*shared);
  return {std::move(shared), requirements, tests};
}

void register_lsp_services(cursiv::SharedCoreServices& sharedServices) {
  register_requirements(sharedServices);
  register_tests(sharedServices);
}

}  // namespace req
