#pragma once

#include <vector>

#include "cursiv/protocol/Types.hpp"
#include "cursiv/text/Position.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/workspace/Document.hpp"

// What this extends, and what extends it. Same three steps as the call
// hierarchy: the client expands one level per request.

namespace cursiv {

class TypeHierarchyProvider {
 public:
  virtual ~TypeHierarchyProvider() noexcept = default;

  // Precondition: called under the workspace read lock.
  [[nodiscard]] virtual std::vector<lsp::TypeHierarchyItem>
  prepareTypeHierarchy(const Document& document, Position position,
                       const CancellationToken&) const = 0;

  [[nodiscard]] virtual std::vector<lsp::TypeHierarchyItem> supertypes(
      const lsp::TypeHierarchyItem& item, const CancellationToken&) const = 0;

  [[nodiscard]] virtual std::vector<lsp::TypeHierarchyItem> subtypes(
      const lsp::TypeHierarchyItem& item, const CancellationToken&) const = 0;
};

}  // namespace cursiv
