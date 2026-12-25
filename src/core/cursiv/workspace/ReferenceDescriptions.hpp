#pragma once

#include <algorithm>
#include <cstddef>
#include <ranges>
#include <span>
#include <unordered_map>
#include <utility>
#include <vector>

#include "cursiv/syntax-tree/CstNode.hpp"
#include "cursiv/text/TextOffset.hpp"
#include "cursiv/utils/Cancellation.hpp"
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

class ReferenceDescriptions {
 public:
  void append(DocumentId target, ReferenceBatches batches,
              const CancellationToken& token = kNoCancel) {
    std::erase_if(batches, [&](const auto& batch) {
      throwIfCancelled(token);
      return batch.empty();
    });
    if (batches.empty()) return;
    auto [at, inserted] = _byTarget.try_emplace(target, std::move(batches));
    if (!inserted)
      for (auto& batch : batches) {
        throwIfCancelled(token);
        at->second.push_back(std::move(batch));
      }
  }

  [[nodiscard]] auto targets() const& { return _byTarget | std::views::keys; }

  auto targets() const&& = delete;

  [[nodiscard]] auto forTarget(DocumentId target) const& {
    std::span<const std::vector<ReferenceSite>> batches;
    if (auto at = _byTarget.find(target); at != _byTarget.end())
      batches = at->second;
    return batches | std::views::join;
  }

  auto forTarget(DocumentId) const&& = delete;

  // Transfer all batches to the index without copying sites.
  void consume(auto&& visit) && {
    for (auto& [target, batches] : _byTarget) visit(target, std::move(batches));
  }

  [[nodiscard]] std::size_t size() const noexcept {
    std::size_t count = 0;
    for (const auto& [id, batches] : _byTarget)
      for (const auto& sites : batches) count += sites.size();
    return count;
  }

 private:
  std::unordered_map<DocumentId, ReferenceBatches> _byTarget;
};

}  // namespace cursiv
