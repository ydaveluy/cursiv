// Translates the core `References` answer. Names come from the target
// document's language, not the asking one.
#pragma once

#include <vector>

#include "cursiv/navigation/DefinitionProvider.hpp"
#include "cursiv/protocol/Types.hpp"
#include "cursiv/services/CoreServices.hpp"
#include "cursiv/services/DefaultCoreService.hpp"
#include "cursiv/text/Position.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/workspace/Document.hpp"

namespace cursiv {

class DefaultDefinitionProvider : public DefinitionProvider,
                                  protected DefaultCoreService {
 public:
  explicit DefaultDefinitionProvider(const CoreServices& core) noexcept
      : DefaultCoreService(core) {}

  [[nodiscard]] std::vector<lsp::LocationLink> getDefinition(
      const Document& document, Position position,
      const CancellationToken& token) const override;
};

}  // namespace cursiv
