#include "domainmodel/DomainModelRenameProvider.hpp"

#include <algorithm>
#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "cursiv/parser/Parser.hpp"
#include "cursiv/references/References.hpp"
#include "cursiv/rpc/RequestError.hpp"
#include "cursiv/services/SharedCoreServices.hpp"
#include "cursiv/syntax-tree/Cst.hpp"
#include "cursiv/text/Position.hpp"
#include "cursiv/text/Range.hpp"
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

// Keep the gaps between matching tokens. A shorter name drops separators and
// spaces, and is refused if a comment would be lost.
std::string replace_part(const cursiv::Cst& cst, cursiv::TextRange span,
                         cursiv::TextRange part, std::string_view name) {
  std::string text;
  text.reserve(span.end - span.begin + name.size());
  auto copied = span.begin;
  for (auto at = cst.leafAfter(part.begin);
       at < cst.size() && cst[at].begin < part.end; at = cst.nextLeaf(at)) {
    const auto& leaf = cst[at];
    if (name.empty()) {
      if (leaf.isHidden())
        throw cursiv::RequestError("a shorter name would drop a comment");
      copied = leaf.end;
      continue;
    }
    if (leaf.isHidden()) continue;
    text.append(cst.text().substr(copied, leaf.begin - copied));
    copied = leaf.end;
    const auto length = leaf.end == part.end ? name.size()
                        : name.front() == '.'
                            ? 1
                            : std::min(name.find('.'), name.size());
    text.append(name.substr(0, length));
    name.remove_prefix(length);
  }
  text.append(cst.text().substr(copied, span.end - copied));
  return text;
}

}  // namespace

std::optional<cursiv::Range> DomainModelRenameProvider::prepareRename(
    const cursiv::Document& document, cursiv::Position position,
    const cursiv::CancellationToken& token) const {
  const auto& text = document.textDocument();
  const auto found = services.references->findDeclarations(
      document, text.offsetAt(position, token), token);
  if (found.span.begin >= found.span.end) return std::nullopt;
  auto span = found.span;
  if (found && cursiv::ast_cast<ast::Type>(found.targets.front())) {
    const auto part = name_part(document.parseResult.cst(), span, 0);
    if (!part) return std::nullopt;
    span = *part;
  }
  return text.rangeAt(span.begin, span.end, token);
}

std::vector<DomainModelRenameProvider::RenameSite>
DomainModelRenameProvider::renameSites(
    std::span<const cursiv::AstNode* const> targets, std::string_view newName,
    const cursiv::CancellationToken& token) const {
  const auto* package =
      cursiv::ast_cast<ast::PackageDeclaration>(targets.front());
  // The editor may return the declaration with its comments and spaces.
  // Read its identifiers once and keep each site's own trivia.
  std::string spelling;
  if (package && newName.find_first_of(" /\t\r\n") != newName.npos) {
    const auto text = "package " + std::string(newName) + " {}";
    const auto parsed = services.parser->parse(text, token);
    const auto* model = parsed.valueAs<ast::DomainModel>();
    if (!parsed.accepted || !parsed.diagnostics.empty() || !model
        || model->elements.size() != 1)
      return {};
    const auto* renamed =
        cursiv::ast_cast<ast::PackageDeclaration>(model->elements.front());
    if (!renamed || !renamed->elements.empty()) return {};
    spelling = renamed->name;
    newName = spelling;
  }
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
      else
        collect({&node, 1}, suffix);
    }
  }
  return sites;
}

}  // namespace dm
