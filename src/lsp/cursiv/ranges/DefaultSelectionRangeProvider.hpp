// Finds the records containing the offset, from the outermost to the
// innermost, and answers inside-out.
#pragma once

#include <span>
#include <vector>

#include "cursiv/protocol/Types.hpp"
#include "cursiv/ranges/SelectionRangeProvider.hpp"
#include "cursiv/text/Position.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/workspace/Document.hpp"

namespace cursiv {

class DefaultSelectionRangeProvider : public SelectionRangeProvider {
 public:
  [[nodiscard]] std::vector<lsp::SelectionRange> getSelectionRanges(
      const Document& document, std::span<const Position> positions,
      const CancellationToken& token) const override;
};

}  // namespace cursiv
