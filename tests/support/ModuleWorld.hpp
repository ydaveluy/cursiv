#pragma once

#include <string>
#include <utility>
#include <vector>

#include "cursiv/workspace/Document.hpp"
#include "support/World.hpp"
#include "workspace/lsp/LspModule.hpp"
#include "workspace/lsp/LspServices.hpp"

namespace support {

// The workspace language as its module installs it, with qualified names.
struct ModuleWorld {
  ws::WorkspaceLanguage services = ws::create_lsp_services();
  ws::WorkspaceSharedServices& shared = *services.shared;
  ws::WorkspaceServices& language = services.language;

  std::vector<cursiv::Document*> built(
      std::vector<std::pair<std::string, std::string>> sources) const {
    return support::built(shared, std::move(sources));
  }
};

}  // namespace support
