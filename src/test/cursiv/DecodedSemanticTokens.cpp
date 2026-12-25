#include "cursiv/DecodedSemanticTokens.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>

#include "cursiv/Disposable.hpp"
#include "cursiv/ExpectFunction.hpp"
#include "cursiv/ExpectationError.hpp"
#include "cursiv/ParseHelper.hpp"
#include "cursiv/ReplacedIndices.hpp"
#include "cursiv/protocol/Types.hpp"
#include "cursiv/semantic/SemanticTokenProvider.hpp"
#include "cursiv/services/LspServices.hpp"
#include "cursiv/text/Position.hpp"
#include "cursiv/text/TextOffset.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/TextDocument.hpp"

namespace cursiv::test {

DecodedSemanticTokensWithRanges highlightHelper(
    const LspServices& services, const ExpectedBase& input,
    const std::source_location& at) {
  ReplacedIndices replaced = replaceIndices(input, at);
  const std::shared_ptr<Document> document =
      parseHelper(services, std::move(replaced.output), input.parseOptions);
  const Disposable cleanup = detail::documentDisposable(services, document);
  const auto& provider =
      detail::required(services.semanticTokenProvider, "semantic token");
  lsp::SemanticTokensParams params;
  params.textDocument.uri = document->uri;
  const lsp::SemanticTokens encoded =
      provider.semanticHighlight(*document, params, kNoCancel);
  const std::vector<std::string> types =
      provider.semanticTokensOptions().legend.tokenTypes;

  // Five integers per token: a group cut short is a fault of the provider.
  expectedFunction(std::to_string(encoded.data.size() % 5), "0",
                   "the semantic tokens are not whole groups of five integers",
                   at);

  DecodedSemanticTokensWithRanges out;
  out.ranges = std::move(replaced.ranges);
  const TextDocument& textDocument = document->textDocument();
  if (!encoded.data.empty())
    out.source = std::make_shared<const std::string>(textDocument.getText());
  std::uint32_t line = 0;
  std::uint32_t character = 0;
  for (std::size_t i = 0; i + 4 < encoded.data.size(); i += 5) {
    const auto deltaLine = encoded.data[i];
    line += deltaLine;
    if (deltaLine != 0) character = 0;
    character += encoded.data[i + 1];
    const auto length = encoded.data[i + 2];
    const TextOffset begin =
        textDocument.offsetAt(Position{line, character}, kNoCancel);
    const TextOffset end =
        textDocument.offsetAt(Position{line, character + length}, kNoCancel);
    const auto type = static_cast<std::size_t>(encoded.data[i + 3]);
    out.tokens.emplace_back(
        begin, type < types.size() ? types[type] : std::string(),
        encoded.data[i + 4],
        std::string_view(*out.source).substr(begin, end - begin));
  }
  return out;
}

void expectSemanticToken(const DecodedSemanticTokensWithRanges& decoded,
                         const DecodedTokenOptions& options,
                         const std::source_location& at) {
  const auto* range = detail::markerAt(decoded.ranges, options.rangeIndex, at);
  if (range == nullptr) return;
  const auto count = std::ranges::count_if(
      decoded.tokens, [&](const DecodedSemanticToken& token) {
        return token.tokenType == options.tokenType &&
               (!options.tokenModifiers ||
                token.tokenModifiers == *options.tokenModifiers) &&
               token.offset == range->first &&
               token.offset + token.text.size() == range->second;
      });
  expectedFunction(std::to_string(count), "1",
                   options.tokenType + " token at bytes " +
                       std::to_string(range->first) + ".." +
                       std::to_string(range->second),
                   at);
}

}  // namespace cursiv::test
