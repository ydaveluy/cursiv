#include "cursiv/workspace/DefaultReferenceDescriptionProvider.hpp"

#include <algorithm>
#include <cstddef>
#include <span>
#include <unordered_map>
#include <utility>
#include <vector>

#include "cursiv/execution/TaskScheduler.hpp"
#include "cursiv/services/SharedCoreServices.hpp"
#include "cursiv/syntax-tree/AstNode.hpp"
#include "cursiv/syntax-tree/DocumentReferences.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/utils/macros.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/DocumentId.hpp"
#include "cursiv/workspace/ReferenceDescriptions.hpp"

namespace cursiv {

namespace {

using Sites = std::unordered_map<DocumentId, ReferenceBatches>;

// Groups the sites of one run of references by target file.
struct Run {
  // Most runs name one file: its sites get the run's room at once.
  std::size_t room = 0;
  Sites sites;
  // The group of each ancestor walked, so a deep tree is walked once.
  std::unordered_map<const AstNode*, ReferenceBatches*> known;
  // The last target's parent, group and batch.
  const AstNode* parent = nullptr;
  ReferenceBatches* group = nullptr;
  std::vector<ReferenceSite>* batch = nullptr;

  void append(TextOffset begin, TextOffset end, const AstNode& target,
              bool multi, const CancellationToken& token) {
    if (parent && target.parent == parent && batch->size() != batch->capacity())
      batch->emplace_back(begin, end, target.cstNodeId, multi);
    else
      selectAndAppend(begin, end, target, multi, token);
  }

  // Out of line and called last, so `append` stays free of stack traffic.
  CURSIV_NOINLINE void selectAndAppend(TextOffset begin, TextOffset end,
                                       const AstNode& target, bool multi,
                                       const CancellationToken& token) {
    auto* const batches = groupOf(target, token);
    parent = target.parent;
    if (batches != group || batch->size() == batch->capacity()) {
      group = batches;
      if (group->empty())
        group->emplace_back().reserve(std::exchange(room, 0));
      else if (group->back().size() >= detail::kReferenceRun)
        group->emplace_back().reserve(detail::kReferenceRun);
      batch = &group->back();
    }
    batch->emplace_back(begin, end, target.cstNodeId, multi);
  }

  ReferenceBatches* groupOf(const AstNode& target,
                            const CancellationToken& token) {
    const auto* const start = target.parent ? target.parent : &target;
    const auto* at = start;
    ReferenceBatches* batches = nullptr;
    unsigned steps = 0;
    while (!batches) {
      if ((++steps & 0x3ff) == 0) throwIfCancelled(token);
      if (const auto hit = known.find(at); hit != known.end()) {
        batches = hit->second;
      } else if (at->parent) {
        at = at->parent;
      } else {
        const auto* document = ast_cast<Document>(at);
        batches = &sites[document ? document->id : kNoDocument];
      }
    }
    for (const auto* p = start; p != at; p = p->parent) {
      if ((++steps & 0x3ff) == 0) throwIfCancelled(token);
      known.emplace(p, batches);
    }
    return batches;
  }
};

}  // namespace

ReferenceDescriptions DefaultReferenceDescriptionProvider::createDescriptions(
    const Document& document, const CancellationToken& cancelToken) const {
  const auto* references = document.parseResult.references.get();
  if (!references || references->handles.empty()) return {};
  const std::span handles(references->handles);
  auto& scheduler = *shared.taskScheduler;
  const auto threads = scheduler.workerCount() + 1;
  const auto width = std::max(detail::kReferenceRun, handles.size() / threads);
  std::vector<Sites> runs(TaskScheduler::runCount(handles.size(), width));
  scheduler.parallelFor(
      cancelToken, handles, width,
      [&](std::span<const detail::RefHandle> run, std::size_t index) {
        Run out;
        out.room = std::min(run.size(), detail::kReferenceRun);
        references->visitResolved(run, cancelToken,
                                  [&](TextOffset begin, TextOffset end,
                                      const AstNode& target, bool multi) {
                                    out.append(begin, end, target, multi,
                                               cancelToken);
                                  });
        runs[index] = std::move(out.sites);
      });

  ReferenceDescriptions result;
  for (auto& sites : runs) {
    for (auto& [id, batches] : sites) {
      throwIfCancelled(cancelToken);
      batches.back().shrink_to_fit();
      result.append(id, std::move(batches), cancelToken);
    }
  }
  return result;
}

}  // namespace cursiv
