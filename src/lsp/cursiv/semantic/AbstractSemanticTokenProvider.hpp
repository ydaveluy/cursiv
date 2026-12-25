// What every semantic token provider shares: the legend, the wire encoding, and
// the last answer per document that `full/delta` sends its edits from. A
// language says only which spans get which colour, in `computeHighlighting`.
#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "cursiv/protocol/Types.hpp"
#include "cursiv/semantic/SemanticTokenProvider.hpp"
#include "cursiv/text/TextOffset.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/utils/FunctionRef.hpp"
#include "cursiv/utils/TransparentStringHash.hpp"
#include "cursiv/workspace/Document.hpp"

namespace cursiv {

// One coloured span: `type` indexes `tokenTypes()`, and `modifiers` holds one
// bit per index of `tokenModifiers()`, for the first 31 only.
struct SemanticToken {
  TextOffset begin = 0;
  TextOffset end = 0;
  std::uint32_t type = 0;
  std::uint32_t modifiers = 0;
};

using SemanticTokenAcceptor = FunctionRef<void(SemanticToken)>;

class AbstractSemanticTokenProvider : public SemanticTokenProvider {
 public:
  // The names of the type indices and modifier bits, the protocol's by default.
  // A language appends its own, so languages of one server share the indices.
  [[nodiscard]] virtual std::span<const std::string_view> tokenTypes() const;
  [[nodiscard]] virtual std::span<const std::string_view> tokenModifiers()
      const;

  // The legend, with `full`, `delta` and `range`.
  [[nodiscard]] lsp::SemanticTokensOptions semanticTokensOptions()
      const override;

  [[nodiscard]] lsp::SemanticTokens semanticHighlight(
      const Document& document, const lsp::SemanticTokensParams& params,
      const CancellationToken& token) const override;
  [[nodiscard]] lsp::SemanticTokens semanticHighlightRange(
      const Document& document, const lsp::SemanticTokensRangeParams& params,
      const CancellationToken& token) const override;
  [[nodiscard]] std::variant<lsp::SemanticTokens, lsp::SemanticTokensDelta>
  semanticHighlightDelta(const Document& document,
                         const lsp::SemanticTokensDeltaParams& params,
                         const CancellationToken& token) const override;

  void didClose(const Document& document) const override;

  // The index of a type and the bit of a modifier, by name. Nothing, and no
  // bit, for a name the legend does not hold, or a modifier past the 31st.
  [[nodiscard]] std::optional<std::uint32_t> tokenType(
      std::string_view name) const;
  [[nodiscard]] std::uint32_t tokenModifier(std::string_view name) const;

 protected:
  // Accepts every non-empty token touching `[begin, end)`, in any order. Of
  // overlapping tokens, the one starting first wins, then the longer, then the
  // first accepted. Called under the workspace read lock, by several threads
  // at once: each has its slice of the text.
  virtual void computeHighlighting(const Document& document, TextOffset begin,
                                   TextOffset end, SemanticTokenAcceptor accept,
                                   const CancellationToken& token) const = 0;

 private:
  [[nodiscard]] std::vector<std::uint32_t> encode(
      const Document& document, TextOffset begin, TextOffset end,
      const CancellationToken& token) const;
  // Cache the result for an open document. Only a delta can give its
  // data to the cache, as a full response still needs to send it.
  std::optional<lsp::SemanticTokensDelta> keep(
      const Document& document, lsp::SemanticTokens& answer,
      const CancellationToken& token, std::string_view previousId = {}) const;

  using Tokens = std::vector<std::uint32_t>;
  struct Answer {
    std::string id;
    std::shared_ptr<const Tokens> data;
  };
  mutable std::mutex _mutex;
  mutable std::unordered_map<std::string, Answer, detail::TransparentStringHash,
                             std::equal_to<>>
      _answers;
};

}  // namespace cursiv
