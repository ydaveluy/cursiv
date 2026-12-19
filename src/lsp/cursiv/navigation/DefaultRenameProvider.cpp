#include "cursiv/navigation/DefaultRenameProvider.hpp"

#include <lsp/types.h>

#include <algorithm>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

#include "cursiv/grammar/Grammar.hpp"
#include "cursiv/parser/Parser.hpp"
#include "cursiv/references/NameProvider.hpp"
#include "cursiv/references/References.hpp"
#include "cursiv/services/CoreServices.hpp"
#include "cursiv/services/SharedCoreServices.hpp"
#include "cursiv/syntax-tree/AstNode.hpp"
#include "cursiv/syntax-tree/Cst.hpp"
#include "cursiv/syntax-tree/CstNode.hpp"
#include "cursiv/syntax-tree/CstNodeView.hpp"
#include "cursiv/syntax-tree/CstUtils.hpp"
#include "cursiv/syntax-tree/ParseResult.hpp"
#include "cursiv/text/LspPosition.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/DocumentId.hpp"
#include "cursiv/workspace/Documents.hpp"
#include "cursiv/workspace/ReferenceDescription.hpp"
#include "cursiv/workspace/TextDocument.hpp"
#include "lsp/uri.h"

namespace cursiv {

namespace {

// What a name is written as: the member its record writes, the class of the
// node it writes it into, and whether a repair produced any part of it.
struct NameRole {
  std::string_view property;
  const AstTypeTag* owner = nullptr;
  bool repaired = false;
};

// The role of the innermost visible record that spans exactly `[begin, end)`
// and writes a member; none if there is no such record.
[[nodiscard]] std::optional<NameRole> name_role_at(const Cst& cst,
                                                   TextOffset begin,
                                                   TextOffset end) {
  const Grammar* const grammar = cst.grammar();
  if (grammar == nullptr) return std::nullopt;
  const NodeId first = begin == 0 ? 0 : cst.leafAfter(begin - 1);
  if (first == cst.size()) return std::nullopt;
  for (NodeId id = first; id < cst.size() && cst[id].end <= end; ++id) {
    const CstNode& record = cst[id];
    if (record.begin != begin || record.end != end || record.isHidden())
      continue;
    const std::string_view property = grammar->recordProperty(record);
    if (property.empty()) continue;
    const AstNode* const owner = ownerOfLeaf(cst, id);
    if (owner == nullptr) continue;
    // A qualified name may hold a segment the repair inserted.
    bool repaired = false;
    for (NodeId at = cst.subtreeBegin(id); at <= id && !repaired; ++at)
      repaired = cst[at].isRecovered();
    return NameRole{property, owner->type, repaired};
  }
  return std::nullopt;
}

}  // namespace

std::optional<lsp::Range> DefaultRenameProvider::prepareRename(
    const Document& document, lsp::Position position,
    const CancellationToken& token) const {
  throwIfCancelled(token);
  // The span is the leaf range of either arm of `findDeclarations` -- a
  // cross-reference or a declaration's own name -- so one call answers both.
  // An unresolved reference is still renamable: `rename` fixes the typo alone.
  const Declaration found = services.references->findDeclarations(
      document, document.textDocument().offsetAt(fromLsp(position)), token);
  if (!found && found.span.end <= found.span.begin) return std::nullopt;
  return toLsp(
      document.textDocument().rangeAt(found.span.begin, found.span.end));
}

std::vector<DefaultRenameProvider::RenameSite>
DefaultRenameProvider::renameSites(std::span<const AstNode* const> targets,
                                   std::string_view newName,
                                   const CancellationToken& token) const {
  std::vector<RenameSite> sites;
  for (const ReferenceDescription& row :
       services.references->findReferences(targets, {true, kNoDocument}, token))
    sites.push_back({.document = row.sourceDocumentId,
                     .span = {row.sourceBegin, row.sourceEnd},
                     .text = std::string(newName)});
  return sites;
}

bool DefaultRenameProvider::isNameOfLanguage(
    const Document& source, std::span<const RenameSite> sites,
    const CancellationToken& token) const {
  if (source.language == nullptr || !source.hasAst()) return false;
  const std::string_view text = source.textDocument().getText();

  // Substitutes every site at once, as the edits apply, and refuses an empty
  // text, which a zero-width record could read back as the name.
  std::string candidate;
  TextOffset copied = 0;
  for (const RenameSite& site : sites) {
    if (site.text.empty() || site.span.begin < copied ||
        site.span.end < site.span.begin || site.span.end > text.size())
      return false;
    candidate.append(text.substr(copied, site.span.begin - copied));
    candidate.append(site.text);
    copied = site.span.end;
  }
  candidate.append(text.substr(copied));
  // The tree slices `candidate`, so both live exactly as long as this frame.
  const ParseResult reparsed =
      parseDocumentText(*source.language, source.uri, candidate, token);

  const ParseResult& before = source.parseResult;
  if (before.accepted && !reparsed.accepted) return false;
  // Under recovery a parse accepts anything and pays for it in diagnostics, so
  // the count is the real verdict and `accepted` alone would pass a keyword.
  if (reparsed.diagnostics.size() > before.diagnostics.size()) return false;

  // Each replacement must keep a record of its own, with no repaired part, that
  // writes what the old name wrote. The old name may itself have been repaired.
  TextOffset at = 0;
  copied = 0;
  for (const RenameSite& site : sites) {
    throwIfCancelled(token);
    at += site.span.begin - copied;
    copied = site.span.end;
    const auto length = static_cast<TextOffset>(site.text.size());
    const std::optional<NameRole> was =
        name_role_at(before.cst(), site.span.begin, site.span.end);
    if (const std::optional<NameRole> now =
            name_role_at(reparsed.cst(), at, at + length);
        !was || !now || now->repaired || now->property != was->property ||
        now->owner != was->owner)
      return false;
    at += length;
  }
  return true;
}

std::optional<lsp::WorkspaceEdit> DefaultRenameProvider::rename(
    const Document& document, lsp::Position position, std::string_view newName,
    const CancellationToken& token) const {
  throwIfCancelled(token);
  const Declaration found = services.references->findDeclarations(
      document, document.textDocument().offsetAt(fromLsp(position)), token);
  lsp::WorkspaceEdit edit;
  auto& changes = edit.changes.emplace();
  const auto rewrite = [&](const Document& source,
                           std::span<const RenameSite> sites) {
    if (!isNameOfLanguage(source, sites, token)) return false;
    auto& edits = changes[lsp::Uri::parse(source.uri)];
    edits.reserve(sites.size());
    for (const RenameSite& site : sites) {
      throwIfCancelled(token);
      edits.push_back({.range = toLsp(source.textDocument().rangeAt(
                           site.span.begin, site.span.end)),
                       .newText = site.text});
    }
    return true;
  };
  if (!found) {
    const RenameSite typo{document.id, found.span, std::string(newName)};
    if (found.span.end <= found.span.begin || !rewrite(document, {&typo, 1}))
      return std::nullopt;
    return edit;
  }
  // A declaration that writes no name has none to rename: its site would be
  // its whole record.
  const AstNode* target = found.targets.front();
  const Document* declaringDocument = target->getDocument();
  if (declaringDocument == nullptr) return std::nullopt;
  const auto* language = declaringDocument->language;
  if (!language || !language->nameProvider ||
      !language->nameProvider->getNameNode(*target, declaringDocument))
    return std::nullopt;

  // Of the sites over one span the last returned is kept: reversed, the
  // stable sort puts it first.
  std::vector<RenameSite> sites = renameSites(found.targets, newName, token);
  const auto key = [](const RenameSite& site) {
    return std::tuple{site.document, site.span.begin, site.span.end};
  };
  std::ranges::reverse(sites);
  std::ranges::stable_sort(sites, {}, key);
  const auto repeats = std::ranges::unique(sites, {}, key);
  sites.erase(repeats.begin(), repeats.end());

  // Each touched document is read back with all its sites, by its own
  // language; one refusal refuses the whole rename.
  const Documents& store = *services.shared().documents;
  for (auto first = sites.begin(); first != sites.end();) {
    throwIfCancelled(token);
    const auto last =
        std::ranges::find_if(first, sites.end(), [&](const RenameSite& site) {
          return site.document != first->document;
        });
    const std::shared_ptr<Document> source = store.getDocument(first->document);
    if (source && !rewrite(*source, {first, last})) return std::nullopt;
    first = last;
  }
  if (changes.empty()) return std::nullopt;
  return edit;
}

}  // namespace cursiv
