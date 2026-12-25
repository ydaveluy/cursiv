#include "cursiv/navigation/DefaultRenameProvider.hpp"

#include <algorithm>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

#include "cursiv/content/TextDocumentContentProvider.hpp"
#include "cursiv/execution/TaskScheduler.hpp"
#include "cursiv/grammar/Grammar.hpp"
#include "cursiv/parser/Parser.hpp"
#include "cursiv/protocol/Types.hpp"
#include "cursiv/references/NameProvider.hpp"
#include "cursiv/references/References.hpp"
#include "cursiv/rpc/RequestError.hpp"
#include "cursiv/services/CoreServices.hpp"
#include "cursiv/services/SharedCoreServices.hpp"
#include "cursiv/services/SharedLspServices.hpp"
#include "cursiv/syntax-tree/AstNode.hpp"
#include "cursiv/syntax-tree/Cst.hpp"
#include "cursiv/syntax-tree/CstNode.hpp"
#include "cursiv/syntax-tree/CstNodeView.hpp"
#include "cursiv/syntax-tree/CstUtils.hpp"
#include "cursiv/syntax-tree/ParseResult.hpp"
#include "cursiv/text/Position.hpp"
#include "cursiv/text/Range.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/DocumentId.hpp"
#include "cursiv/workspace/Documents.hpp"
#include "cursiv/workspace/ReferenceDescription.hpp"
#include "cursiv/workspace/TextDocument.hpp"

namespace cursiv {

namespace {

// The node and property written by the name, including any repaired part.
struct NameRole {
  std::string_view property;
  const AstNode* owner = nullptr;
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
    return NameRole{property, owner, repaired};
  }
  return std::nullopt;
}

// Whether `declaration` writes its name. One that does not has none to rename:
// its site would be its whole record.
[[nodiscard]] bool writes_name(const AstNode& declaration,
                               const CancellationToken& token) {
  const Document* const document = declaration.getDocument();
  return document != nullptr && document->language->nameProvider->getNameNode(
                                    declaration, document, token);
}

[[noreturn]] void refuse(std::string_view newName, const Document& source) {
  throw RequestError("cannot rename to '" + std::string(newName) +
                     "': the edit would not read back as a name in " +
                     source.uri);
}

}  // namespace

std::optional<Range> DefaultRenameProvider::prepareRename(
    const Document& document, Position position,
    const CancellationToken& token) const {
  throwIfCancelled(token);
  // The span is the leaf range of either arm of `findDeclarations` -- a
  // cross-reference or a declaration's own name -- so one call answers both.
  // An unresolved reference is still renamable: `rename` fixes the typo alone.
  const Declaration found = services.references->findDeclarations(
      document, document.textDocument().offsetAt(position, token), token);
  if (found ? !writes_name(*found.targets.front(), token)
            : found.span.end <= found.span.begin)
    return std::nullopt;
  if (served(document) ||
      std::ranges::any_of(found.targets, [&](const AstNode* target) {
        const Document* const home = target->getDocument();
        return home != nullptr && served(*home);
      }))
    return std::nullopt;
  return document.textDocument().rangeAt(found.span.begin, found.span.end,
                                         token);
}

std::vector<DefaultRenameProvider::RenameSite>
DefaultRenameProvider::renameSites(std::span<const AstNode* const> targets,
                                   std::string_view newName,
                                   const CancellationToken& token) const {
  std::vector<RenameSite> sites;
  for (const ReferenceDescription& row : services.references->findReferences(
           targets, {true, kNoDocument}, token)) {
    throwIfCancelled(token);
    sites.push_back({.document = row.sourceDocumentId,
                     .span = {row.sourceBegin, row.sourceEnd},
                     .text = std::string(newName)});
  }
  return sites;
}

bool DefaultRenameProvider::served(const Document& document) const {
  return detail::isServed(_lsp.lspShared.textDocumentContentProvider.get(),
                          document.uri);
}

bool DefaultRenameProvider::validRename(const Document& source,
                                        std::span<const RenameSite> sites,
                                        const CancellationToken& token) const {
  if (!source.hasAst()) return false;
  const std::string_view text = source.textDocument().getText();

  // Substitutes every site at once, as the edits apply, and refuses an empty
  // text, which a zero-width record could read back as the name.
  std::string candidate;
  candidate.reserve(text.size());
  TextOffset copied = 0;
  for (const RenameSite& site : sites) {
    throwIfCancelled(token);
    if (site.text.empty() || site.span.begin < copied ||
        site.span.end < site.span.begin || site.span.end > text.size())
      return false;
    candidate.append(text.substr(copied, site.span.begin - copied));
    candidate.append(site.text);
    copied = site.span.end;
  }
  candidate.append(text.substr(copied));
  const auto& language = *source.language;
  const ParseResult reparsed =
      parseDocumentText(language, source.uri, candidate, token);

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
        now->owner->type != was->owner->type)
      return false;
    at += length;
  }
  return true;
}

std::optional<lsp::WorkspaceEdit> DefaultRenameProvider::rename(
    const Document& document, Position position, std::string_view newName,
    const CancellationToken& token) const {
  throwIfCancelled(token);
  const Declaration found = services.references->findDeclarations(
      document, document.textDocument().offsetAt(position, token), token);
  lsp::WorkspaceEdit edit;
  auto& changes = edit.changes.emplace();
  const auto rewrite = [&](const Document& source,
                           std::span<const RenameSite> sites) {
    if (served(source))
      throw RequestError("cannot rename: " + source.uri + " is read-only");
    auto& edits = changes[source.uri];
    edits.reserve(sites.size());
    for (const RenameSite& site : sites) {
      throwIfCancelled(token);
      edits.push_back({.range = source.textDocument().rangeAt(
                           site.span.begin, site.span.end, token),
                       .newText = site.text});
    }
  };
  if (!found) {
    if (found.span.end <= found.span.begin) return std::nullopt;
    const RenameSite typo{document.id, found.span, std::string(newName)};
    if (!validRename(document, {&typo, 1}, token)) refuse(newName, document);
    rewrite(document, {&typo, 1});
    return edit;
  }
  if (!writes_name(*found.targets.front(), token)) return std::nullopt;

  // Of the sites over one span the last returned is kept: reversed, the
  // stable sort puts it first.
  std::vector<RenameSite> sites = renameSites(found.targets, newName, token);
  if (sites.empty()) refuse(newName, document);
  if (const auto key =
          [&](const RenameSite& site) {
            throwIfCancelled(token);
            return std::tuple{site.document, site.span.begin, site.span.end};
          };
      std::ranges::adjacent_find(sites, std::ranges::greater_equal{}, key) !=
      sites.end()) {
    std::ranges::reverse(sites);
    std::ranges::stable_sort(sites, {}, key);
    const auto repeats = std::ranges::unique(sites, {}, key);
    sites.erase(repeats.begin(), repeats.end());
  }

  // Validate each document independently before assembling the workspace edit.
  struct File {
    std::shared_ptr<Document> source;
    std::span<const RenameSite> sites;
    bool valid = false;
  };
  std::vector<File> files;
  for (auto first = sites.begin(); first != sites.end();) {
    throwIfCancelled(token);
    const auto last =
        std::ranges::find_if(first, sites.end(), [&](const RenameSite& site) {
          return site.document != first->document;
        });
    files.push_back(
        {shared.documents->getDocument(first->document), {first, last}});
    if (!files.back().source) return std::nullopt;
    first = last;
  }
  shared.taskScheduler->parallelFor(token, files, [&](File& file) {
    file.valid = validRename(*file.source, file.sites, token);
  });
  for (const File& file : files) {
    if (!file.valid) refuse(newName, *file.source);
    rewrite(*file.source, file.sites);
  }
  return edit;
}

}  // namespace cursiv
