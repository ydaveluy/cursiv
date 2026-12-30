#include "cursiv/validation/SpellingActions.hpp"

#include <algorithm>
#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_set>
#include <vector>

#include "cursiv/references/ScopeProvider.hpp"
#include "cursiv/services/CoreServices.hpp"
#include "cursiv/syntax-tree/AstNode.hpp"
#include "cursiv/syntax-tree/DocumentReferences.hpp"
#include "cursiv/syntax-tree/ReferenceInfo.hpp"
#include "cursiv/text/TextRange.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/utils/CaseFold.hpp"
#include "cursiv/utils/Nearest.hpp"
#include "cursiv/utils/edit_distance.hpp"
#include "cursiv/validation/Diagnostic.hpp"
#include "cursiv/validation/DocumentValidator.hpp"
#include "cursiv/workspace/AstNodeDescription.hpp"
#include "cursiv/workspace/Document.hpp"

namespace cursiv {
namespace {

constexpr unsigned kSpelledSites = 64;
constexpr std::size_t kMaxSuggestions = 3;

std::vector<detail::QuickFix> near_names(const Document& document,
                                         const CoreServices& language,
                                         const ReferenceInfo& site,
                                         TextRange range,
                                         const CancellationToken& token) {
  std::vector<detail::QuickFix> fixes;
  const std::string_view text = site.referenceText;
  // Under three bytes every name is a neighbour.
  if (text.size() < 3) return fixes;
  // Only the name is written again: the quotes or the escape around it stay. A
  // source that spells it otherwise tells no place to write one.
  const auto at = document.textDocument()
                      .getText()
                      .substr(range.begin, range.end - range.begin)
                      .rfind(text);
  if (at == std::string_view::npos) return fixes;
  range.begin += static_cast<TextOffset>(at);
  range.end = range.begin + static_cast<TextOffset>(text.size());
  const std::size_t limit = text.size() < 4 ? 1 : text.size() < 8 ? 2 : 3;
  // Only the best are kept: a scope may hold thousands of near names.
  detail::Nearest<std::string_view> nearest(kMaxSuggestions);
  std::unordered_set<std::string_view> seen;
  (void)language.scopeProvider->visitScopeEntries(
      site, [&](const AstNodeDescription& entry) {
        throwIfCancelled(token);
        if (entry.name == text || entry.name.size() + limit < text.size() ||
            text.size() + limit < entry.name.size())
          return true;
        // A case that differs is the likeliest slip, ahead of any edit.
        const std::size_t distance =
            foldedEqual(entry.name, text)
                ? 0
                : detail::edit_distance<char>(entry.name, text, limit);
        if (distance > limit) return true;
        // Among equals, this document's names come first. An outer scope
        // re-surfaces what an inner one already gave.
        const std::size_t rank =
            2 * distance + (entry.documentId != document.id ? 1 : 0);
        if (nearest.wants(rank) && seen.insert(entry.name).second)
          nearest.add(rank, entry.name);
        return nearest.wants(0);
      });
  for (const std::string_view name : nearest.take())
    fixes.push_back(
        {"Replace with '" + std::string(name) + "'", range, std::string(name)});
  return fixes;
}

}  // namespace

std::vector<std::vector<detail::QuickFix>> detail::spelling_actions(
    const Document& document, std::span<const Diagnostic* const> diagnostics,
    unsigned& spelt, const CancellationToken& token) {
  std::vector<std::vector<detail::QuickFix>> fixes(diagnostics.size());
  const DocumentReferences* const references =
      document.parseResult.references.get();
  const auto asked = [](const Diagnostic& d) {
    return dataCode(d) == kLinkingError && d.range.begin != d.range.end;
  };
  if (references == nullptr || spelt >= kSpelledSites ||
      std::ranges::none_of(diagnostics,
                           [&](const Diagnostic* d) { return asked(*d); }))
    return fixes;
  // The asked diagnostics by span, so a site finds its own without a scan.
  std::vector<std::tuple<TextOffset, TextOffset, std::size_t>> wanted;
  for (std::size_t i = 0; i < diagnostics.size(); ++i)
    if (const Diagnostic& d = *diagnostics[i]; asked(d))
      wanted.emplace_back(d.range.begin, d.range.end, i);
  std::ranges::sort(wanted);
  // The sites are spelt in the order the validator lists them.
  references->visitUnresolved(
      token, [&](LinkingErrorKind why, TextOffset begin, TextOffset end,
                 const ReferenceInfo& site) {
        if (why != LinkingErrorKind::NotFound || begin == end ||
            spelt >= kSpelledSites)
          return;
        bool here = false;
        for (auto at = std::ranges::lower_bound(
                 wanted, std::tuple{begin, end, std::size_t{0}});
             at != wanted.end() && std::get<0>(*at) == begin &&
             std::get<1>(*at) == end;
             ++at)
          if (const std::size_t i = std::get<2>(*at); fixes[i].empty()) {
            fixes[i] = near_names(document, *document.language, site,
                                  diagnostics[i]->range, token);
            here = true;
          }
        if (here) ++spelt;
      });
  return fixes;
}

}  // namespace cursiv
