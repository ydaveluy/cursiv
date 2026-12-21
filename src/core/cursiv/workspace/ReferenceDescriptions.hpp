#pragma once

#include <cstddef>
#include <unordered_map>
#include <vector>

#include "cursiv/syntax-tree/CstNode.hpp"
#include "cursiv/text/TextOffset.hpp"
#include "cursiv/workspace/DocumentId.hpp"

namespace cursiv {

// The provider describes one source. The target file is the group key.
struct ReferenceSite {
  TextOffset sourceBegin = 0;
  TextOffset sourceEnd = 0;
  NodeId targetSymbolId = kNoNode;
  bool multiReference = false;

  bool operator==(const ReferenceSite&) const = default;
};

// Consecutive batches for one target file, in traversal order.
using ReferenceBatches = std::vector<std::vector<ReferenceSite>>;

struct ReferenceDescriptions {
  std::unordered_map<DocumentId, ReferenceBatches> byTarget;

  [[nodiscard]] std::size_t size() const noexcept {
    std::size_t count = 0;
    for (const auto& [id, batches] : byTarget)
      for (const auto& sites : batches) count += sites.size();
    return count;
  }
};

}  // namespace cursiv
