// Every service's type must be complete here: its `unique_ptr` needs it to
// destroy. These includes are used even where no name is.
#include "cursiv/services/LspServices.hpp"  // NOLINT(misc-include-cleaner)

#include <memory>

#include "cursiv/actions/CodeLensProvider.hpp"  // NOLINT(misc-include-cleaner)
#include "cursiv/actions/DefaultCodeActionProvider.hpp"  // NOLINT(misc-include-cleaner)
#include "cursiv/actions/DocumentColorProvider.hpp"  // NOLINT(misc-include-cleaner)
#include "cursiv/actions/DocumentLinkProvider.hpp"  // NOLINT(misc-include-cleaner)
#include "cursiv/completion/DefaultCompletionProvider.hpp"  // NOLINT(misc-include-cleaner)
#include "cursiv/formatting/Formatter.hpp"  // NOLINT(misc-include-cleaner)
#include "cursiv/hierarchy/CallHierarchyProvider.hpp"  // NOLINT(misc-include-cleaner)
#include "cursiv/hierarchy/TypeHierarchyProvider.hpp"  // NOLINT(misc-include-cleaner)
#include "cursiv/hover/DefaultHoverProvider.hpp"  // NOLINT(misc-include-cleaner)
#include "cursiv/navigation/DeclarationProvider.hpp"  // NOLINT(misc-include-cleaner)
#include "cursiv/navigation/DefaultDefinitionProvider.hpp"  // NOLINT(misc-include-cleaner)
#include "cursiv/navigation/DefaultDocumentHighlightProvider.hpp"  // NOLINT(misc-include-cleaner)
#include "cursiv/navigation/DefaultReferencesProvider.hpp"  // NOLINT(misc-include-cleaner)
#include "cursiv/navigation/DefaultRenameProvider.hpp"  // NOLINT(misc-include-cleaner)
#include "cursiv/navigation/ImplementationProvider.hpp"  // NOLINT(misc-include-cleaner)
#include "cursiv/navigation/LinkedEditingRangeProvider.hpp"  // NOLINT(misc-include-cleaner)
#include "cursiv/navigation/TypeDefinitionProvider.hpp"  // NOLINT(misc-include-cleaner)
#include "cursiv/ranges/DefaultFoldingRangeProvider.hpp"  // NOLINT(misc-include-cleaner)
#include "cursiv/ranges/DefaultSelectionRangeProvider.hpp"  // NOLINT(misc-include-cleaner)
#include "cursiv/semantic/InlayHintProvider.hpp"  // NOLINT(misc-include-cleaner)
#include "cursiv/semantic/SemanticTokenProvider.hpp"  // NOLINT(misc-include-cleaner)
#include "cursiv/semantic/SignatureHelpProvider.hpp"  // NOLINT(misc-include-cleaner)
#include "cursiv/symbols/DefaultDocumentSymbolProvider.hpp"  // NOLINT(misc-include-cleaner)

namespace cursiv {

LspServices::LspServices(SharedLspServices& sharedServices) noexcept
    : lspShared(sharedServices) {
  bindShared(sharedServices);
}

LspServices::~LspServices() noexcept = default;

void installDefaultLspServices(LspServices& services) {
  installDefaultCoreServices(services);
  if (services.documentSymbolProvider == nullptr)
    services.documentSymbolProvider =
        std::make_unique<DefaultDocumentSymbolProvider>(services);
  if (services.definitionProvider == nullptr)
    services.definitionProvider =
        std::make_unique<DefaultDefinitionProvider>(services);
  if (services.referencesProvider == nullptr)
    services.referencesProvider =
        std::make_unique<DefaultReferencesProvider>(services);
  if (services.renameProvider == nullptr)
    services.renameProvider = std::make_unique<DefaultRenameProvider>(services);
  if (services.documentHighlightProvider == nullptr)
    services.documentHighlightProvider =
        std::make_unique<DefaultDocumentHighlightProvider>(services);
  if (services.foldingRangeProvider == nullptr)
    services.foldingRangeProvider =
        std::make_unique<DefaultFoldingRangeProvider>(services);
  if (services.selectionRangeProvider == nullptr)
    services.selectionRangeProvider =
        std::make_unique<DefaultSelectionRangeProvider>();
  if (services.hoverProvider == nullptr)
    services.hoverProvider = std::make_unique<DefaultHoverProvider>(services);
  if (services.completionProvider == nullptr)
    services.completionProvider =
        std::make_unique<DefaultCompletionProvider>(services);
  // The quick fixes: the validator attached the possible repairs to the
  // diagnostics; this turns them into client edits.
  if (services.codeActionProvider == nullptr)
    services.codeActionProvider = std::make_unique<DefaultCodeActionProvider>();
}

}  // namespace cursiv
