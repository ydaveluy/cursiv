#include "domainmodel/DomainModelRenameProvider.hpp"

#include <algorithm>
#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "cursiv/references/References.hpp"
#include "cursiv/services/SharedCoreServices.hpp"
#include "cursiv/syntax-tree/Cst.hpp"
#include "cursiv/text/LspPosition.hpp"
#include "cursiv/workspace/Documents.hpp"
#include "domainmodel/ast.hpp"

namespace dm {

namespace {

std::size_t segments(std::string_view name) {
  return 1 + static_cast<std::size_t>(std::ranges::count(name, '.'));
}

// Count from the right: a reference may omit any enclosing packages.
// Only visible identifiers count, even when a comment contains a dot.
std::optional<cursiv::TextRange> name_part(const cursiv::Cst& cst,
                                           cursiv::TextRange span,
                                           std::size_t suffix,
                                           std::size_t width = 1) {
  if (span.begin >= span.end) return std::nullopt;
  auto at = cst.leafAfter(span.end - 1);
  cursiv::TextOffset end = 0;
  while (at < cst.size() && cst[at].begin >= span.begin) {
    const auto& leaf = cst[at];
    if (!leaf.isHidden() && cst.text(leaf) != ".") {
      if (suffix) {
        --suffix;
      } else {
        if (end == 0) end = leaf.end;
        if (--width == 0) return cursiv::TextRange{leaf.begin, end};
      }
    }
    if (at == 0) break;
    at = cst.leafBefore(at);
  }
  return std::nullopt;
}

// Match the old tokens from the left, carrying comments through even
// inside a dotted package name. The last identifier takes any extra suffix.
std::string replace_part(const cursiv::Cst& cst, cursiv::TextRange span,
                         cursiv::TextRange part, std::string_view name) {
  std::string text;
  text.reserve(span.end - span.begin + name.size());
  text.append(cst.text().substr(span.begin, part.begin - span.begin));
  for (auto at = cst.leafAfter(part.begin);
       at < cst.size() && cst[at].end < part.end; at = cst.nextLeaf(at)) {
    if (cst[at].isHidden()) {
      text.append(cst.text(at));
    } else if (!name.empty()) {
      const auto length =
          name.front() == '.' ? 1 : std::min(name.find('.'), name.size());
      text.append(name.substr(0, length));
      name.remove_prefix(length);
    }
  }
  text.append(name);
  text.append(cst.text().substr(part.end, span.end - part.end));
  return text;
}

}  // namespace

std::optional<lsp::Range> DomainModelRenameProvider::prepareRename(
    const cursiv::Document& document, lsp::Position position,
    const cursiv::CancellationToken& token) const {
  const auto& text = document.textDocument();
  const auto found = services.references->findDeclarations(
      document, text.offsetAt(cursiv::fromLsp(position), token), token);
  if (found.span.begin >= found.span.end) return std::nullopt;
  auto span = found.span;
  if (found && cursiv::ast_cast<ast::Type>(found.targets.front())) {
    const auto part = name_part(document.parseResult.cst(), span, 0);
    if (!part) return std::nullopt;
    span = *part;
  }
  return cursiv::toLsp(text.rangeAt(span.begin, span.end, token));
}

std::vector<DomainModelRenameProvider::RenameSite>
DomainModelRenameProvider::renameSites(
    std::span<const cursiv::AstNode* const> targets, std::string_view newName,
    const cursiv::CancellationToken& token) const {
  const auto* package =
      cursiv::ast_cast<ast::PackageDeclaration>(targets.front());
  const auto width = package ? segments(package->name) : 1;
  const auto& store = *services.shared().documents;
  std::vector<RenameSite> sites;
  const auto collect = [&](std::span<const cursiv::AstNode* const> nodes,
                           std::size_t suffix) {
    for (const auto& ref : services.references->findReferences(
             nodes, {suffix == 0, cursiv::kNoDocument}, token)) {
      cursiv::throwIfCancelled(token);
      const auto source = store.getDocument(ref.sourceDocumentId);
      if (!source) continue;
      const auto& cst = source->parseResult.cst();
      const cursiv::TextRange span{ref.sourceBegin, ref.sourceEnd};
      const auto part = name_part(cst, span, suffix, width);
      if (!part) continue;
      sites.push_back(
          {source->id, span, replace_part(cst, span, *part, newName)});
    }
  };
  collect(targets, 0);
  if (!package) return sites;

  // A package contributes its name only to references that spell it.
  std::vector<std::pair<const ast::PackageDeclaration*, std::size_t>> pending{
      {package, 1}};
  while (!pending.empty()) {
    const auto [parent, suffix] = pending.back();
    pending.pop_back();
    for (const cursiv::AstNode* node : parent->elements) {
      cursiv::throwIfCancelled(token);
      if (const auto* child = cursiv::ast_cast<ast::PackageDeclaration>(node))
        pending.emplace_back(child, suffix + segments(child->name));
      else if (node)
        collect({&node, 1}, suffix);
    }
  }
  return sites;
}

}  // namespace dm
