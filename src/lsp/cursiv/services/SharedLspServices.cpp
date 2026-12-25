// Every service's type must be complete here: its `unique_ptr` needs it to
// destroy. These includes are used even where no name is.

#include "cursiv/services/SharedLspServices.hpp"  // NOLINT(misc-include-cleaner)

#include <memory>
#include <string_view>

#include "cursiv/McpService.hpp"  // NOLINT(misc-include-cleaner)
#include "cursiv/completion/DefaultFuzzyMatcher.hpp"  // NOLINT(misc-include-cleaner)
#include "cursiv/content/TextDocumentContentProvider.hpp"  // NOLINT(misc-include-cleaner)
#include "cursiv/runtime/DefaultLanguageServer.hpp"  // NOLINT(misc-include-cleaner)
#include "cursiv/runtime/LanguageClient.hpp"  // NOLINT(misc-include-cleaner)
#include "cursiv/services/ExecuteCommandHandler.hpp"  // NOLINT(misc-include-cleaner)
#include "cursiv/symbols/DefaultNodeKindProvider.hpp"  // NOLINT(misc-include-cleaner)
#include "cursiv/symbols/DefaultWorkspaceSymbolProvider.hpp"  // NOLINT(misc-include-cleaner)
#include "cursiv/workspace/DefaultConfigurationProvider.hpp"  // NOLINT(misc-include-cleaner)
#include "cursiv/workspace/DocumentSaveHandler.hpp"  // NOLINT(misc-include-cleaner)
#include "cursiv/workspace/FileOperationHandler.hpp"  // NOLINT(misc-include-cleaner)
#include "cursiv/workspace/LspDocumentBuilder.hpp"
#include "cursiv/workspace/NotebookDocuments.hpp"  // NOLINT(misc-include-cleaner)

namespace cursiv {

SharedLspServices::SharedLspServices() noexcept = default;
SharedLspServices::~SharedLspServices() noexcept = default;

std::string_view SharedLspServices::firstMissingService() const {
  if (const std::string_view missing =
          SharedCoreServices::firstMissingService();
      !missing.empty())
    return missing;
  if (workspaceSymbolProvider == nullptr) return "workspaceSymbolProvider";
  if (nodeKindProvider == nullptr) return "nodeKindProvider";
  if (fuzzyMatcher == nullptr) return "fuzzyMatcher";
  if (languageServer == nullptr) return "languageServer";
  if (configurationProvider == nullptr) return "configurationProvider";
  return {};
}

void installDefaultSharedLspServices(SharedLspServices& shared) {
  if (shared.documentBuilder == nullptr)
    shared.documentBuilder = std::make_unique<LspDocumentBuilder>(shared);
  installDefaultSharedCoreServices(shared);
  if (shared.workspaceSymbolProvider == nullptr)
    shared.workspaceSymbolProvider =
        std::make_unique<DefaultWorkspaceSymbolProvider>(shared);
  if (shared.nodeKindProvider == nullptr)
    shared.nodeKindProvider = std::make_unique<DefaultNodeKindProvider>();
  if (shared.fuzzyMatcher == nullptr)
    shared.fuzzyMatcher = std::make_unique<DefaultFuzzyMatcher>();
  if (shared.languageServer == nullptr)
    shared.languageServer = std::make_unique<DefaultLanguageServer>(shared);
  if (shared.configurationProvider == nullptr)
    shared.configurationProvider =
        std::make_unique<DefaultConfigurationProvider>(shared);
}

}  // namespace cursiv
