#include "cursiv/workspace/LspDocumentBuilder.hpp"

#include <optional>
#include <span>
#include <string>
#include <utility>

#include "cursiv/services/CoreServices.hpp"
#include "cursiv/services/SharedLspServices.hpp"
#include "cursiv/utils/JsonValue.hpp"
#include "cursiv/workspace/ConfigurationProvider.hpp"

namespace cursiv {

LspDocumentBuilder::LspDocumentBuilder(SharedLspServices& shared)
    : DefaultDocumentBuilder(shared), _lsp(shared) {}

// The section is the language id `DefaultConfigurationProvider::sections()`
// requests under.
BuildOptions LspDocumentBuilder::updateBuildOptionsFor(
    const CoreServices& language) const {
  const std::string& languageId = language.languageMetaData.languageId;
  if (languageId.empty()) return updateBuildOptions();
  const std::optional<JsonValue> validation =
      _lsp.configurationProvider->getConfiguration(languageId, "validation");
  if (!validation.has_value()) return updateBuildOptions();
  auto categories =
      detail::validation_categories(*validation, *language.validationRegistry);
  if (categories.empty()) return updateBuildOptions();
  return BuildOptions{true, std::move(categories)};
}

}  // namespace cursiv
