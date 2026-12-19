#include "cursiv/workspace/DefaultReferenceDescriptionProvider.hpp"

#include <cstddef>
#include <optional>
#include <span>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "cursiv/execution/TaskScheduler.hpp"
#include "cursiv/services/SharedCoreServices.hpp"
#include "cursiv/syntax-tree/AstNode.hpp"
#include "cursiv/syntax-tree/DocumentReferences.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/utils/macros.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/DocumentId.hpp"
#include "cursiv/workspace/ReferenceDescription.hpp"
#include "cursiv/workspace/ReferenceDescriptions.hpp"

namespace cursiv {

namespace {

struct TargetHash {
  std::size_t operator()(const ReferenceDescription& row) const noexcept {
    const auto d = static_cast<std::size_t>(row.targetDocumentId);
    const auto s = static_cast<std::size_t>(row.targetSymbolId);
    return d ^ (s + 0x9e3779b9u + (d << 6u) + (d >> 2u));
  }
};

bool same_span(const ReferenceDescription& a,
               const ReferenceDescription& b) noexcept {
  return a.sourceBegin == b.sourceBegin && a.sourceEnd == b.sourceEnd;
}

struct LargeGroup {
  std::size_t first = 0;
  std::optional<std::unordered_set<ReferenceDescription, TargetHash>> seen;

  // Scan nearby targets first and hash the rest of a long run.
  CURSIV_NOINLINE bool drawn(const std::vector<ReferenceDescription>& rows,
                             ReferenceDescription row) {
    unsigned compared = 0;
    for (auto it = rows.rbegin(); it != rows.rend() && same_span(*it, row);
         ++it) {
      if (*it == row) return true;
      if (++compared == 16) break;
    }
    if (compared < 16) return false;

    if (!seen || rows.size() != first + seen->size()) {
      first = rows.size();
      while (first != 0 && same_span(rows[first - 1], row)) --first;
      seen.emplace(rows.begin() + first, rows.end());
    }
    return !seen->insert(row).second;
  }
};

// The document of each target. A target answers for its siblings; past that,
// a short walk remembers nothing, and a long one is remembered: the next one
// stops where it reaches it, so a deep chain is walked once.
class TargetDocuments {
 public:
  [[nodiscard]] const Document* of(const AstNode& node) {
    if (node.parent != nullptr && node.parent == _parent) return _document;
    const AstNode* at = &node;
    std::size_t steps = 0;
    const Document* targetDocument = nullptr;
    for (;;) {
      if (!_known.empty())
        if (const auto hit = _known.find(at); hit != _known.end()) {
          targetDocument = hit->second;
          break;
        }
      if (at->parent == nullptr) {
        targetDocument = ast_cast<Document>(at);
        break;
      }
      at = at->parent;
      ++steps;
    }
    if (steps > kShort)
      for (const AstNode* p = &node; p != at; p = p->parent)
        _known.emplace(p, targetDocument);
    _parent = node.parent;
    _document = targetDocument;
    return targetDocument;
  }

 private:
  static constexpr std::size_t kShort = 64;
  // The last target's parent, and the document found from it.
  const AstNode* _parent = nullptr;
  const Document* _document = nullptr;
  std::unordered_map<const AstNode*, const Document*> _known;
};

}  // namespace

ReferenceDescriptions DefaultReferenceDescriptionProvider::createDescriptions(
    const Document& document, const CancellationToken& cancelToken) const {
  const DocumentReferences* const references =
      document.parseResult.references.get();
  if (references == nullptr) return {};
  const std::span handles(references->handles);

  // One row per resolved target, as the inverse table groups rows by target:
  // every member of a multi reference's set finds it. Two targets built on one
  // CST record share one row. A reference pointing nowhere is no edge.
  const auto describe = [&](std::span<const detail::RefHandle> run) {
    std::vector<ReferenceDescription> rows;
    rows.reserve(run.size());
    LargeGroup large;
    TargetDocuments targetDocuments;
    references->visitResolved(run, [&](TextOffset begin, TextOffset end,
                                       const AstNode& target, bool multi) {
      throwIfCancelled(cancelToken);
      const Document* const home = targetDocuments.of(target);
      const ReferenceDescription row{
          .sourceDocumentId = document.id,
          .sourceBegin = begin,
          .sourceEnd = end,
          .targetDocumentId = home ? home->id : kNoDocument,
          .targetSymbolId = target.cstNodeId,
          .local = home == &document,
          .multiReference = multi};
      if (rows.empty() || !same_span(rows.back(), row) ||
          !large.drawn(rows, row))
        rows.push_back(row);
    });
    return rows;
  };

  auto& scheduler = *shared.taskScheduler;
  ReferenceDescriptions rows;
  if (handles.size() < 2 * detail::kReferenceRun ||
      scheduler.workerCount() == 0) {
    rows.append(describe(handles));
    return rows;
  }

  // Each worker fills the slot of its run; they finish in any order.
  std::vector<std::vector<ReferenceDescription>> runs(handles.size() /
                                                      detail::kReferenceRun);
  scheduler.parallelFor(
      cancelToken, handles, detail::kReferenceRun,
      [&](std::span<const detail::RefHandle> run) {
        runs[static_cast<std::size_t>(run.data() - handles.data()) /
             detail::kReferenceRun] = describe(run);
      });
  // A span that ends one run and starts the next is grouped across the seam:
  // its rows join the run that holds its first one, appended once complete.
  auto* open = &runs.front();
  LargeGroup large;
  for (auto& run : std::span(runs).subspan(1)) {
    auto rest = run.begin();
    if (!open->empty())
      for (; rest != run.end() && same_span(open->back(), *rest); ++rest)
        if (!large.drawn(*open, *rest)) open->push_back(*rest);
    run.erase(run.begin(), rest);
    if (run.empty()) continue;
    rows.append(std::move(*open));
    open = &run;
    large = {};
  }
  rows.append(std::move(*open));
  return rows;
}

}  // namespace cursiv
