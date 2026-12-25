#pragma once

#include <memory>

#include "cursiv/workspace/FileSystemProvider.hpp"
#include "requirements/LspServices.hpp"

namespace req {

// The shared services and both languages of the example, created in one call.
struct RequirementsLanguage {
  std::unique_ptr<RequirementsSharedServices> shared;
  RequirementsServices& requirements;
  RequirementsServices& tests;
};

RequirementsLanguage create_lsp_services(
    std::unique_ptr<cursiv::FileSystemProvider> files = nullptr);

void register_lsp_services(cursiv::SharedCoreServices& sharedServices);

}  // namespace req
