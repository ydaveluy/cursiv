#include "cursiv/ExpectedHover.hpp"

#include <memory>
#include <optional>
#include <source_location>
#include <string>
#include <variant>

#include "cursiv/ExpectFunction.hpp"
#include "cursiv/ExpectationError.hpp"
#include "cursiv/ExpectedBase.hpp"
#include "cursiv/ParseHelper.hpp"
#include "cursiv/ReplacedIndices.hpp"
#include "cursiv/hover/HoverProvider.hpp"
#include "cursiv/protocol/Types.hpp"
#include "cursiv/services/LspServices.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/TextDocument.hpp"

namespace cursiv::test {

void expectHover(const LspServices& services, const ExpectedHover& input,
                 const std::source_location& at) {
  detail::run_check(at, [&] {
    const ReplacedIndices marked = replaceIndices(detail::baseOf(input), at);
    const std::shared_ptr<Document> document =
        parseDocument(services, marked.output, input.parseOptions);
    const Disposable cleanup = detail::documentDisposable(services, document);

    const auto* const caret = detail::markerAt(marked.indices, input.index, at);
    if (!caret) return;
    const std::optional<lsp::Hover> hover =
        detail::required(services.hoverProvider, "hover")
            .getHoverContent(
                *document,
                document->textDocument().positionAt(*caret, kNoCancel),
                kNoCancel);

    // Only markup is prose: the deprecated `MarkedString` arms answer
    // nothing.
    std::optional<std::string> content;
    if (hover.has_value())
      if (const auto* const markup =
              std::get_if<lsp::MarkupContent>(&hover->contents))
        content = markup->value;

    // Presence first: no hover text can then pass for no hover.
    const bool wanted = input.hover.has_value() || input.hoverMatches;
    expectedFunction(
        content.has_value() ? "a hover" : "no hover",
        wanted ? "a hover" : "no hover",
        content.has_value() ? "the hover reads '" + *content + "'" : "", at);
    if (!content.has_value()) return;
    if (input.hover.has_value())
      expectedFunction(*content, *input.hover, "hover", at);
    if (input.hoverMatches)
      expectedFunction(input.hoverMatches(*content) ? "true" : "false", "true",
                       "hover '" + *content + "' does not match", at);
  });
}

}  // namespace cursiv::test
