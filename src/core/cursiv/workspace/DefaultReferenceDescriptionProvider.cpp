#include "cursiv/workspace/DefaultReferenceDescriptionProvider.hpp"

#include <algorithm>
#include <cstddef>
#include <optional>
#include <span>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "cursiv/execution/TaskScheduler.hpp"
#include "cursiv/services/SharedCoreServices.hpp"
#include "cursiv/syntax-tree/AstNode.hpp"
#include "cursiv/syntax-tree/DocumentReferences.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/DocumentId.hpp"
#include "cursiv/workspace/ReferenceDescriptions.hpp"

namespace cursiv {

namespace {

// Siblings share a parent. Remember the path from that parent to the document
// so later targets in a deep tree stop at the first known ancestor.
class TargetDocuments {
 public:
  DocumentId of(const AstNode& node, const CancellationToken& token) {
    const auto* parent = node.parent;
    if (!parent) return idOf(&node);
    if (parent == _parent) return _id;
    const auto* at = parent;
    unsigned steps = 0;
    while (at->parent) {
      if ((++steps & 0x3ff) == 0) throwIfCancelled(token);
      const auto hit = _known.find(at);
      if (hit != _known.end()) {
        _id = hit->second;
        break;
      }
      at = at->parent;
    }
    if (!at->parent) _id = idOf(at);
    _parent = parent;
    for (; parent != at; parent = parent->parent) {
      if ((++steps & 0x3ff) == 0) throwIfCancelled(token);
      _known.emplace(parent, _id);
    }
    return _id;
  }

 private:
  static DocumentId idOf(const AstNode* node) {
    const auto* document = ast_cast<Document>(node);
    return document ? document->id : kNoDocument;
  }
  const AstNode* _parent = nullptr;
  DocumentId _id = kNoDocument;
  std::unordered_map<const AstNode*, DocumentId> _known;
};

struct Target {
  DocumentId document;
  ReferenceSite site;
  bool operator==(const Target&) const = default;
};

struct TargetHash {
  std::size_t operator()(const Target& target) const noexcept {
    const auto d = static_cast<std::size_t>(target.document);
    return d ^
           (target.site.targetSymbolId + 0x9e3779b9u + (d << 6u) + (d >> 2u));
  }
};

bool same_span(const Target& a, const Target& b) {
  return a.site.sourceBegin == b.site.sourceBegin &&
         a.site.sourceEnd == b.site.sourceEnd;
}

// Only the first span can continue a previous run. Hold it until the
// preceding run is known, then append it to that run in traversal order.
struct Run {
  std::vector<Target> prefix;
  std::unordered_map<DocumentId, ReferenceBatches> sites;
  std::optional<Target> first;
  std::unordered_set<Target, TargetHash> seen;
  DocumentId last = kNoDocument;
  ReferenceBatches* bucket = nullptr;

  void append(const Target& row) {
    if (!first || !same_span(*first, row)) {
      first = row;
      if (!seen.empty()) seen.clear();
    } else if (*first == row || !seen.insert(row).second) {
      return;
    }
    if (!bucket || last != row.document) {
      last = row.document;
      bucket = &sites[last];
    }
    if (bucket->empty() || bucket->back().size() == detail::kReferenceRun) {
      bucket->emplace_back();
    }
    bucket->back().push_back(row.site);
  }

  void publish(ReferenceDescriptions& result, const CancellationToken& token) {
    for (auto& [id, batches] : sites) {
      // Only the last batch can have unused slots.
      batches.back().shrink_to_fit();
      auto& dest = result.byTarget[id];
      for (auto& batch : batches) {
        throwIfCancelled(token);
        dest.push_back(std::move(batch));
      }
    }
  }
};

}  // namespace

ReferenceDescriptions DefaultReferenceDescriptionProvider::createDescriptions(
    const Document& document, const CancellationToken& cancelToken) const {
  const auto* references = document.parseResult.references.get();
  if (!references || references->handles.empty()) return {};
  const std::span handles(references->handles);
  auto& scheduler = *shared.taskScheduler;
  // Keep one writer per available thread, including the caller.
  const auto threads = scheduler.workerCount() + 1;
  const auto width = std::max(detail::kReferenceRun, handles.size() / threads);
  std::vector<Run> runs(TaskScheduler::runCount(handles.size(), width));
  scheduler.parallelFor(
      cancelToken, handles, width,
      [&](std::span<const detail::RefHandle> run, std::size_t index) {
        auto& out = runs[index];
        TargetDocuments documents;
        references->visitResolved(
            run, cancelToken,
            [&](TextOffset begin, TextOffset end, const AstNode& target,
                bool multi) {
              const Target row{documents.of(target, cancelToken),
                               {begin, end, target.cstNodeId, multi}};
              if (index != 0 && !out.first &&
                  (out.prefix.empty() || same_span(out.prefix.front(), row)))
                out.prefix.push_back(row);
              else
                out.append(row);
            });
      });

  ReferenceDescriptions result;
  auto* open = &runs.front();
  unsigned steps = 0;
  for (auto& run : std::span(runs).subspan(1)) {
    for (const auto& row : run.prefix) {
      if ((++steps & 0x3ff) == 0) throwIfCancelled(cancelToken);
      open->append(row);
    }
    if (run.sites.empty()) continue;
    open->publish(result, cancelToken);
    open = &run;
  }
  open->publish(result, cancelToken);
  return result;
}

}  // namespace cursiv
