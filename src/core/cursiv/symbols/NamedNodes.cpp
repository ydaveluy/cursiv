#include "cursiv/symbols/NamedNodes.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

#include "cursiv/execution/TaskScheduler.hpp"
#include "cursiv/references/NameProvider.hpp"
#include "cursiv/services/CoreServices.hpp"
#include "cursiv/services/SharedCoreServices.hpp"
#include "cursiv/syntax-tree/AstNode.hpp"
#include "cursiv/syntax-tree/CstNode.hpp"
#include "cursiv/syntax-tree/CstNodeView.hpp"
#include "cursiv/syntax-tree/OwnedNodes.hpp"
#include "cursiv/syntax-tree/ParseResult.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/workspace/Document.hpp"

namespace cursiv {

namespace {

constexpr std::uint32_t kNone = 0xFFFFFFFFU;

}  // namespace

detail::NamedNodes detail::collect_named_nodes(const Document& document,
                                               const CoreServices& services,
                                               const CancellationToken& token) {
  const OwnedNodes all = document.parseResult.nodes();
  const auto records = document.parseResult.cst().size();
  NamedNodes named;
  if (all.empty()) return named;

  // A record can belong to several nodes. Only the first in postorder
  // writes its index, even when the group crosses a worker boundary.
  std::vector opens(records, kNone);
  using Match = std::pair<std::uint32_t, CstNodeView>;
  std::vector<std::vector<Match>> runs(
      TaskScheduler::runCount(all.size(), kSymbolRun));
  services.shared().taskScheduler->parallelFor(
      token, all, kSymbolRun, [&](OwnedNodes run, std::size_t index) {
        auto at = static_cast<std::uint32_t>(index * kSymbolRun);
        auto& matches = runs[index];
        for (const AstNode* node : run) {
          throwIfCancelled(token);
          if (const NodeId record = node->cstNodeId; record < records) {
            if (at == 0 || all[at - 1]->cstNodeId != record) opens[record] = at;
            if (const auto name =
                    services.nameProvider->getNameNode(*node, token, &document))
              matches.emplace_back(at, name);
          }
          ++at;
        }
      });

  std::size_t count = 0;
  for (const auto& run : runs) count += run.size();
  if (count == 0) return named;
  constexpr std::size_t kUnknown = NamedNodes::kNoOwner - 1;
  std::vector rankAt(all.size(), kUnknown);
  named.nodes.reserve(count);
  named.nameNodes.reserve(count);
  for (const auto& run : runs) {
    throwIfCancelled(token);
    for (const auto& [at, name] : run) {
      rankAt[at] = named.nodes.size();
      named.nodes.push_back(all[at]);
      named.nameNodes.push_back(name);
    }
  }

  // The nearest named ancestor of each node on the way, found once: a long
  // chain of unnamed containers is walked by the first symbol under it.
  std::vector<std::uint32_t> walked;
  named.owners.reserve(count);
  for (const AstNode* const node : named.nodes) {
    throwIfCancelled(token);
    std::size_t owner = NamedNodes::kNoOwner;
    walked.clear();
    for (const AstNode* p = node->parent; p != nullptr; p = p->parent) {
      const NodeId record = p->cstNodeId;
      if (record >= opens.size() || opens[record] == kNone) continue;
      std::uint32_t at = opens[record];
      while (at < all.size() && all[at]->cstNodeId == record && all[at] != p)
        ++at;
      if (at == all.size() || all[at] != p) continue;
      if (rankAt[at] != kUnknown) {
        owner = rankAt[at];
        break;
      }
      walked.push_back(at);
    }
    for (const std::uint32_t at : walked) rankAt[at] = owner;
    named.owners.push_back(owner);
  }
  return named;
}

}  // namespace cursiv
