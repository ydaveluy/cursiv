#pragma once

#include <cstddef>
#include <span>
#include <unordered_set>

#include "cursiv/syntax-tree/CstNode.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/utils/FunctionRef.hpp"
#include "cursiv/workspace/AstNodeDescription.hpp"
#include "cursiv/workspace/DocumentId.hpp"
#include "cursiv/workspace/NameQuery.hpp"
#include "cursiv/workspace/ReferenceDescription.hpp"

// What the whole workspace knows: the symbols each document exports, filled
// before linking, and the references each document holds, filled after.

namespace cursiv {

struct Document;

struct ReferenceQuery {
  DocumentId targetDocument;
  NodeId targetSymbol;
  DocumentId sourceDocument = kNoDocument;
};

class IndexManager {
 public:
  virtual ~IndexManager() noexcept = default;

  // Phase `IndexedContent`: what this document exports.
  virtual void updateContent(const Document& document,
                             const CancellationToken& cancelToken) = 0;
  // Phase `IndexedReferences`: what it points at, once linked.
  virtual void updateReferences(const Document& document,
                                const CancellationToken& cancelToken) = 0;

  // False when there was nothing to remove.
  virtual bool removeContent(DocumentId document) = 0;
  virtual bool removeReferences(DocumentId document) = 0;
  virtual bool remove(DocumentId document) = 0;

  // Documents with an indexed reference row, including empty rows.
  [[nodiscard]] virtual std::size_t indexedDocumentCount() const = 0;

  // Sources that refer to changed targets or may see different exports.
  // An empty change set still reports pending changes to visible names.
  [[nodiscard]] virtual std::unordered_set<DocumentId> affectedDocuments(
      const std::unordered_set<DocumentId>& changed) const = 0;

  // Choose sources to retry on update. The builder supplies unindexed sources
  // with broken links. Dependants from affectedDocuments always relink.
  virtual void collectUnresolved(
      const std::unordered_set<DocumentId>& changed,
      std::unordered_set<DocumentId>& sources) const = 0;

  // Every exported symbol, optionally of one type and from some documents (all
  // when empty), by normalized URI then export order. A description kept past
  // the call is valid until its document's exports next change.
  [[nodiscard]] virtual bool visitElements(
      const AstTypeTag* type, std::span<const DocumentId> documents,
      cursiv::FunctionRef<bool(const AstNodeDescription&)> visitor) const = 0;

  // The first export with this name in visitElements order.
  [[nodiscard]] virtual const AstNodeDescription* findByName(
      const NameQuery& query) const = 0;

  // Every match of that name, in `visitElements` order, for a reference that
  // names several. Keep the visitor short: no cache frees memory while it runs.
  // False when it stopped early.
  [[nodiscard]] virtual bool visitByName(
      const NameQuery& query,
      cursiv::FunctionRef<bool(const AstNodeDescription&)> visitor) const = 0;

  // Every reference to one symbol, the reverse of the linker, by source
  // document and then by offset. A visitor, as the rows live in a snapshot
  // held open during the walk. False when the visitor stopped.
  [[nodiscard]] virtual bool visitReferences(
      const ReferenceQuery& query, const CancellationToken& token,
      cursiv::FunctionRef<bool(const ReferenceDescription&)> visitor) const = 0;
};

}  // namespace cursiv
