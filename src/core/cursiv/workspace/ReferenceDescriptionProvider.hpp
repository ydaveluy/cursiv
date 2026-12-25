#pragma once

#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/workspace/ReferenceDescriptions.hpp"

// Every resolved reference the document writes, one row per target: the
// inverse index's only source.

namespace cursiv {

struct Document;

class ReferenceDescriptionProvider {
 public:
  virtual ~ReferenceDescriptionProvider() noexcept = default;

  // Every row of the document. A row may repeat: the index keeps one.
  // Cancellable like every per-document pass.
  [[nodiscard]] virtual ReferenceDescriptions createDescriptions(
      const Document& document, const CancellationToken& cancelToken) const = 0;
};

}  // namespace cursiv
