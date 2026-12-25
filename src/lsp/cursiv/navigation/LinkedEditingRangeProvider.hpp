// Linked editing: the ranges the editor rewrites together as the user types in
// one of them, such as the two names of a tag. No default: only the language
// knows which texts must stay equal.
#pragma once

#include <optional>

#include "cursiv/protocol/Types.hpp"
#include "cursiv/text/Position.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/workspace/Document.hpp"

namespace cursiv {

class LinkedEditingRangeProvider {
 public:
  virtual ~LinkedEditingRangeProvider() noexcept = default;

  // The ranges hold the same text and never overlap. Nothing where no text is
  // linked.
  [[nodiscard]] virtual std::optional<lsp::LinkedEditingRanges>
  getLinkedEditingRanges(const Document& document, Position position,
                         const CancellationToken&) const = 0;
};

}  // namespace cursiv
