#include "cursiv/RangeUtils.hpp"

#include <algorithm>
#include <cstddef>
#include <memory>
#include <optional>
#include <source_location>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "cursiv/ExpectFunction.hpp"
#include "cursiv/ExpectationError.hpp"
#include "cursiv/ExpectedBase.hpp"
#include "cursiv/ParseHelper.hpp"
#include "cursiv/ReplacedIndices.hpp"
#include "cursiv/navigation/DeclarationProvider.hpp"
#include "cursiv/navigation/DefinitionProvider.hpp"
#include "cursiv/navigation/DocumentHighlightProvider.hpp"
#include "cursiv/navigation/ImplementationProvider.hpp"
#include "cursiv/navigation/ReferencesProvider.hpp"
#include "cursiv/navigation/TypeDefinitionProvider.hpp"
#include "cursiv/protocol/Types.hpp"
#include "cursiv/services/LspServices.hpp"
#include "cursiv/text/FiledEdits.hpp"
#include "cursiv/text/Range.hpp"
#include "cursiv/text/TextEdit.hpp"
#include "cursiv/text/TextOffset.hpp"
#include "cursiv/utils/UriUtils.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/TextDocument.hpp"

namespace cursiv::test {

bool isRangeEqual(const Range& lhs, const Range& rhs) { return lhs == rhs; }

std::string rangeToString(const Range& range) {
  return std::to_string(range.start.line) + ':' +
         std::to_string(range.start.character) + "--" +
         std::to_string(range.end.line) + ':' +
         std::to_string(range.end.character);
}

std::string applyEdits(const Document& document,
                       std::span<const TextEdit> edits) {
  return TextDocument::applyEdits(document.textDocument(), edits, kNoCancel);
}

Range detail::markedRange(const Document& document,
                          const std::pair<TextOffset, TextOffset>& span) {
  return document.textDocument().rangeAt(span.first, span.second,
                                         cursiv::kNoCancel);
}

void detail::sort_locations(std::vector<lsp::Location>& locations) {
  std::ranges::sort(locations, [](const lsp::Location& a,
                                  const lsp::Location& b) {
    if (a.uri != b.uri) return a.uri < b.uri;
    const auto key = [](const auto& r) { return std::pair{r.start, r.end}; };
    return key(a.range) < key(b.range);
  });
}

void detail::check_navigation(const LspServices& services,
                              const Document& document, TextOffset caret,
                              NavigationQuery query,
                              std::span<const lsp::Location> expected,
                              const CancellationToken& cancel,
                              const std::source_location& at, bool ordered,
                              bool fullRange) {
  const auto position = document.textDocument().positionAt(caret, cancel);
  std::vector<lsp::Location> actual;
  const auto targets = [&](const auto& provider, auto request) {
    auto links = (provider.*request)(document, position, cancel);
    actual.reserve(links.size());
    for (auto& link : links)
      actual.push_back(
          {std::move(link.targetUri),
           fullRange ? link.targetRange : link.targetSelectionRange});
  };
  switch (query) {
    case NavigationQuery::Definition:
      targets(required(services.definitionProvider, "definition"),
              &DefinitionProvider::getDefinition);
      break;
    case NavigationQuery::Declaration:
      targets(required(services.declarationProvider, "declaration"),
              &DeclarationProvider::getDeclaration);
      break;
    case NavigationQuery::Implementation:
      targets(required(services.implementationProvider, "implementation"),
              &ImplementationProvider::getImplementation);
      break;
    case NavigationQuery::TypeDefinition:
      targets(required(services.typeDefinitionProvider, "type definition"),
              &TypeDefinitionProvider::getTypeDefinition);
      break;
    case NavigationQuery::Highlights: {
      const auto uri = document.uri;
      for (auto& hit : required(services.documentHighlightProvider, "highlight")
                           .getDocumentHighlight(document, position, cancel))
        actual.push_back({uri, hit.range});
      break;
    }
    case NavigationQuery::References:
    case NavigationQuery::ReferencesWithDeclaration:
      actual =
          required(services.referencesProvider, "references")
              .findReferences(
                  document, position,
                  query == NavigationQuery::ReferencesWithDeclaration, cancel);
      break;
  }
  if (!ordered) sort_locations(actual);
  expectedFunction(std::to_string(actual.size()),
                   std::to_string(expected.size()),
                   "number of navigation targets", at);
  for (std::size_t i = 0; i < std::min(actual.size(), expected.size()); ++i) {
    expectedFunction(actual[i].uri, expected[i].uri, "target URI", at);
    expectSameRange(actual[i].range, expected[i].range, at);
  }
}

void detail::check_marked(const LspServices& services,
                          const ExpectedBase& input,
                          std::optional<std::size_t> caret,
                          const MarkedRanges& ranges, NavigationQuery query,
                          const std::source_location& at) {
  run_check(at, [&] {
    const ReplacedIndices marked = replaceIndices(input, at);
    const std::shared_ptr<Document> document =
        parseDocument(services, marked.output, input.parseOptions);
    const Disposable cleanup = documentDisposable(services, document);
    std::vector<lsp::Location> expected;
    const auto add = [&](std::size_t index) {
      if (const auto* range = markerAt(marked.ranges, index, at))
        expected.push_back({document->uri, markedRange(*document, *range)});
    };
    if (const auto* one = std::get_if<std::size_t>(&ranges))
      add(*one);
    else if (const auto* many = std::get_if<std::vector<std::size_t>>(&ranges))
      for (auto index : *many) add(index);
    else
      for (std::size_t i = 0; i < marked.ranges.size(); ++i) add(i);
    if (!caret) sort_locations(expected);
    const auto* first = markerAt(marked.indices, caret.value_or(0), at);
    if (first == nullptr) return;
    for (const TextOffset offset :
         caret ? std::span(first, 1) : std::span(marked.indices))
      check_navigation(services, *document, offset, query, expected, kNoCancel,
                       at, caret.has_value());
  });
}

void detail::expectSameRange(const Range& actual, const Range& expected,
                             const std::source_location& at) {
  expectedFunction(rangeToString(actual), rangeToString(expected), "range", at);
}

std::vector<TextEdit> detail::editsFor(const lsp::WorkspaceEdit& edit,
                                       std::string_view uri) {
  const std::string name = normalizeUri(uri);
  std::vector<TextEdit> edits;
  for (const cursiv::detail::FiledEdit& row :
       cursiv::detail::filed_edits(edit, cursiv::kNoCancel).rows)
    if (row.uri == name) edits.push_back(row.edit);
  return edits;
}

}  // namespace cursiv::test
