#include "cursiv/references/DefaultReferences.hpp"

#include <algorithm>
#include <cstddef>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <tuple>
#include <unordered_set>
#include <vector>

#include "cursiv/references/NameProvider.hpp"
#include "cursiv/references/References.hpp"
#include "cursiv/services/CoreServices.hpp"
#include "cursiv/services/SharedCoreServices.hpp"
#include "cursiv/syntax-tree/AstNode.hpp"
#include "cursiv/syntax-tree/Cst.hpp"
#include "cursiv/syntax-tree/CstNode.hpp"
#include "cursiv/syntax-tree/CstNodeView.hpp"
#include "cursiv/syntax-tree/CstUtils.hpp"
#include "cursiv/syntax-tree/OwnedNodes.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/DocumentId.hpp"
#include "cursiv/workspace/DocumentState.hpp"
#include "cursiv/workspace/Documents.hpp"
#include "cursiv/workspace/IndexManager.hpp"
#include "cursiv/workspace/ReferenceDescription.hpp"

namespace cursiv {

namespace {

// What a reference under the caret denotes: its name's span and every target.
// The narrowest enclosing span wins, whatever the work list order. A name that
// resolved to nothing still keeps the caret: span set, targets empty.
[[nodiscard]] Declaration reference_at(const Document& document,
                                       TextOffset offset,
                                       const CancellationToken& token) {
  Declaration found;
  const DocumentReferences* const references =
      document.parseResult.references.get();
  if (references == nullptr) return found;
  std::optional<TextRange> failed;
  std::unordered_set<const AstNode*> seen;
  references->visitIn(
      offset, offset, token,
      [&](TextOffset begin, TextOffset end, const AstNode& target, bool) {
        if (offset < begin || offset >= end) return;
        if (found && found.span.end - found.span.begin <= end - begin) {
          // The same name, visited once more for another of its targets.
          if (begin == found.span.begin && end == found.span.end &&
              seen.insert(&target).second)
            found.targets.push_back(&target);
          return;
        }
        found.span = TextRange{begin, end};
        found.targets.assign(1, &target);
        seen = {&target};
      },
      [&](LinkingErrorKind, TextOffset begin, TextOffset end,
          const ReferenceInfo&) {
        if (begin == end || offset < begin || offset >= end) return;
        if (failed && failed->end - failed->begin <= end - begin) return;
        failed = TextRange{begin, end};
      });
  if (failed && (!found || failed->end - failed->begin <
                               found.span.end - found.span.begin)) {
    found.span = *failed;
    found.targets.clear();
  }
  return found;
}

// The innermost node at an offset: the leaf the offset sits in, then the
// node that owns it.
[[nodiscard]] const AstNode* node_at(const Document& document,
                                     TextOffset offset) {
  const Cst& cst = document.parseResult.cst();
  const CstLeaf leaf = findLeafAtOffset(cst, offset);
  return leaf ? ownerOfLeaf(cst, leaf.id) : nullptr;
}

// The targets of the reference that gave `row` for `node`: `node` and the rest
// of its group.
[[nodiscard]] std::vector<const AstNode*> row_targets(
    const Documents& store, const ReferenceDescription& row,
    const AstNode& node, const CancellationToken& token) {
  const std::shared_ptr<Document> source =
      store.getDocument(row.sourceDocumentId);
  if (source == nullptr || source->parseResult.references == nullptr) return {};
  return source->parseResult.references->targetsWith(
      node, {row.sourceBegin, row.sourceEnd}, row.multiReference, token);
}

// Whether another node is built on `node`'s CST record: the index then keys
// the rows of both alike.
[[nodiscard]] bool shares_record(const AstNode& node,
                                 const Document& document) {
  const OwnedNodes nodes = document.parseResult.nodes();
  return std::ranges::equal_range(
             nodes, node.cstNodeId, {},
             [](const AstNode* owned) { return owned->cstNodeId; })
             .size() > 1;
}

// The first multi-reference naming the target defines its group, even when
// the query restricts results to another file. A declaration lookup only
// needs that group and can stop there.
[[nodiscard]] std::optional<ReferenceDescription> collect_incoming(
    const SharedCoreServices& shared, const Document& document,
    const AstNode& target, const FindReferencesOptions& options,
    std::vector<ReferenceDescription>* rows, const CancellationToken& token) {
  const bool sharedRecord = shares_record(target, document);
  std::optional<ReferenceDescription> group;
  (void)shared.indexManager->visitReferences(
      {document.id, target.cstNodeId,
       options.includeDeclaration ? kNoDocument : options.documentId},
      token, [&](const ReferenceDescription& row) {
        const bool keep = rows && (options.documentId == kNoDocument ||
                                   options.documentId == row.sourceDocumentId);
        const bool candidate =
            options.includeDeclaration && !group && row.multiReference;
        // Rows are kept by record: another node of it may be the one named.
        if ((keep || candidate) &&
            (!sharedRecord ||
             !row_targets(*shared.documents, row, target, token).empty())) {
          if (candidate) group = row;
          if (keep) rows->push_back(row);
        }
        return rows || !group;
      });
  return group;
}

std::vector<const AstNode*> group_members(
    const SharedCoreServices& shared, const AstNode& node,
    const std::optional<ReferenceDescription>& group,
    const CancellationToken& token) {
  std::vector<const AstNode*> members;
  if (group) members = row_targets(*shared.documents, *group, node, token);
  if (members.empty()) members.push_back(&node);
  return members;
}

// Where a declaration is written: its name when it has one, its own record
// otherwise. A node declaring no name still has a site, and
// `includeDeclaration` asked for it.
[[nodiscard]] CstNodeView declaration_site(
    const AstNode& node, const Document& document,
    const CancellationToken& cancelToken) {
  // The document's language names the node, not the one that referenced it.
  if (const CstNodeView name = document.language->nameProvider->getNameNode(
          node, &document, cancelToken))
    return name;
  const Cst& cst = document.parseResult.cst();
  if (node.cstNodeId == kNoNode || node.cstNodeId >= cst.size()) return {};
  return CstNodeView{&cst, node.cstNodeId};
}

}  // namespace

// A reference first, a declaration second: a caret on a reference is inside
// both regions, and the reference is the more specific answer.
Declaration DefaultReferences::at(const Document& document, TextOffset offset,
                                  const CancellationToken& cancelToken) const {
  throwIfCancelled(cancelToken);
  if (Declaration reference = reference_at(document, offset, cancelToken);
      reference || reference.span.end > reference.span.begin)
    return reference;

  // The caret is on a declaration only when it is on that declaration's name:
  // anywhere else inside it denotes nothing, as a space does.
  Declaration found;
  const AstNode* const node = node_at(document, offset);
  if (node == nullptr) return found;
  const CstNodeView name = document.language->nameProvider->getNameNode(
      *node, &document, cancelToken);
  if (!name || offset < name.begin() || offset >= name.end()) return found;

  found.span = TextRange{name.begin(), name.end()};
  found.targets = getSelfNodes(*node, cancelToken);
  if (found.targets.empty()) {
    const auto group =
        collect_incoming(shared, document, *node, {.includeDeclaration = true},
                         nullptr, cancelToken);
    found.targets = group_members(shared, *node, group, cancelToken);
  }
  return found;
}

std::vector<ReferenceDescription> DefaultReferences::getSelfReferences(
    std::span<const AstNode* const> members,
    const CancellationToken& cancelToken) const {
  std::vector<ReferenceDescription> rows;
  for (const AstNode* const member : members) {
    throwIfCancelled(cancelToken);
    const Document* const declaringDocument = member->getDocument();
    if (declaringDocument == nullptr || member->cstNodeId == kNoNode) continue;
    const CstNodeView site =
        declaration_site(*member, *declaringDocument, cancelToken);
    if (!site) continue;
    rows.push_back({.sourceDocumentId = declaringDocument->id,
                    .sourceBegin = site.begin(),
                    .sourceEnd = site.end(),
                    .targetDocumentId = declaringDocument->id,
                    .targetSymbolId = member->cstNodeId});
  }
  return rows;
}

Declaration DefaultReferences::findDeclarations(
    const Document& document, TextOffset offset,
    const CancellationToken& cancelToken) const {
  throwIfCancelled(cancelToken);
  if (!document.hasAst()) return {};
  if (const DocumentState state = document.state.load();
      document.parseResult.references != nullptr &&
      state >= DocumentState::ComputedScopes && state < DocumentState::Linked)
    document.parseResult.references->forceAt(offset, cancelToken);
  Declaration found = at(document, offset, cancelToken);
  // One retry one byte back, only when nothing contained the offset: a click at
  // the end of a name falls one past it, as a CST span is half-open.
  if (!found && found.span.end <= found.span.begin && offset > 0)
    found = at(document, offset - 1, cancelToken);
  return found;
}

std::vector<ReferenceDescription> DefaultReferences::findReferences(
    std::span<const AstNode* const> targets,
    const FindReferencesOptions& options,
    const CancellationToken& cancelToken) const {
  std::vector<ReferenceDescription> references;
  unsigned steps = 0;
  const auto site = [&](const ReferenceDescription& row) {
    if ((++steps & 0x3ff) == 0) throwIfCancelled(cancelToken);
    return std::tuple{row.sourceDocumentId, row.sourceBegin, row.sourceEnd};
  };

  // The groups drawn, by the site of the multi reference that makes each, with
  // their members: a member asked later finds its group drawn.
  std::map<std::tuple<DocumentId, TextOffset, TextOffset>,
           std::unordered_set<const AstNode*>>
      drawn;
  for (const AstNode* const target : targets) {
    throwIfCancelled(cancelToken);
    // The declaring document, found through the containers: a target from the
    // global index often lives in another file.
    const Document* const declaringDocument = target->getDocument();
    if (declaringDocument == nullptr || target->cstNodeId == kNoNode) continue;

    const auto first = references.size();
    const auto group = collect_incoming(shared, *declaringDocument, *target,
                                        options, &references, cancelToken);
    if (!options.includeDeclaration) continue;
    auto* const done = group ? &drawn[site(*group)] : nullptr;
    if (done && done->contains(target)) continue;
    auto members = getSelfNodes(*target, cancelToken);
    if (members.empty())
      members = group_members(shared, *target, group, cancelToken);
    if (done)
      for (const auto* member : members) {
        if ((++steps & 0x3ff) == 0) throwIfCancelled(cancelToken);
        done->insert(member);
      }
    // A declaration wins a tie with a reference to the same target.
    auto declarations = getSelfReferences(members, cancelToken);
    if (options.documentId != kNoDocument)
      std::erase_if(declarations, [&](const auto& row) {
        return row.sourceDocumentId != options.documentId;
      });
    references.insert(references.begin() + first, declarations.begin(),
                      declarations.end());
  }

  // Most queries already follow index order. Keep the first target when
  // several declarations produce a row for the same site.
  if (!std::ranges::is_sorted(references, {}, site))
    std::ranges::stable_sort(references, {}, site);
  const auto repeats = std::ranges::unique(references, {}, site);
  references.erase(repeats.begin(), repeats.end());
  return references;
}

}  // namespace cursiv
