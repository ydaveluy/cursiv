// The colours written in a document, which the editor shows and lets the user
// change. No default: only the language knows how it writes a colour.
#pragma once

#include <vector>

#include "cursiv/protocol/Types.hpp"
#include "cursiv/text/Range.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/workspace/Document.hpp"

namespace cursiv {

class DocumentColorProvider {
 public:
  virtual ~DocumentColorProvider() noexcept = default;

  [[nodiscard]] virtual std::vector<lsp::ColorInformation> getDocumentColors(
      const Document& document, const CancellationToken&) const = 0;

  // The ways to write the colour the user picked in place of the one at
  // `range`.
  [[nodiscard]] virtual std::vector<lsp::ColorPresentation>
  getColorPresentations(const Document& document, const lsp::Color& color,
                        Range range, const CancellationToken&) const = 0;
};

}  // namespace cursiv
