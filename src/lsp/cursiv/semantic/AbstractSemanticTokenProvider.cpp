#include "cursiv/semantic/AbstractSemanticTokenProvider.hpp"

#include <lsp/types.h>

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "cursiv/text/LspPosition.hpp"
#include "cursiv/text/Position.hpp"
#include "cursiv/text/TextOffset.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/TextDocument.hpp"

namespace cursiv {

namespace {

// One counter for every provider: a document that changes language keeps a
// result id no other answer of its own ever carried.
std::atomic<std::uint64_t> last_result_id{0};

// The largest integer the protocol carries: its `uinteger` is 0 to 2^31 - 1.
constexpr lsp::Uint kMaxUinteger = 0x7FFFFFFFu;

// The five wire integers: `deltaLine` from the previous token's line,
// `deltaStart` from its column but only on the same line. Callers present
// tokens in source order, never overlapping.
void encode_token(std::vector<lsp::Uint>& data, lsp::Uint& prevLine,
                  lsp::Uint& prevChar, lsp::Uint line, lsp::Uint start,
                  lsp::Uint stop, const SemanticToken& token) {
  if (stop <= start) return;
  const lsp::Uint deltaLine = line - prevLine;
  data.push_back(deltaLine);
  data.push_back(deltaLine == 0 ? start - prevChar : start);
  data.push_back(stop - start);
  data.push_back(token.type);
  data.push_back(token.modifiers & kMaxUinteger);
  prevLine = line;
  prevChar = start;
}

// A token cannot cross a line: a multi-line span, such as a block comment, is
// sent as one token per line.
void emit(std::vector<lsp::Uint>& data, TextDocument::Cursor& cursor,
          lsp::Uint& prevLine, lsp::Uint& prevChar, const SemanticToken& token,
          const CancellationToken& cancel) {
  Position from = cursor.positionAt(token.begin);
  while (cursor.crossesLine(token.end)) {
    throwIfCancelled(cancel);
    const Position end = cursor.lineEnd();
    encode_token(data, prevLine, prevChar, from.line, from.character,
                 end.character, token);
    from = cursor.nextLine();
  }
  const Position to = cursor.positionAt(token.end);
  encode_token(data, prevLine, prevChar, from.line, from.character,
               to.character, token);
}

// The integers that encode one token.
constexpr std::size_t kTokenWidth = 5;

// The one edit that turns `before` into `after`, between their common prefix
// and suffix; none when equal. Nothing when the protocol cannot express the
// edit's start or count: the whole answer goes instead.
[[nodiscard]] std::optional<lsp::SemanticTokensDelta> edits_between(
    const std::vector<lsp::Uint>& before, const std::vector<lsp::Uint>& after,
    const CancellationToken& token) {
  lsp::SemanticTokensDelta delta;
  const std::size_t shorter = std::min(before.size(), after.size());
  std::size_t prefix = 0;
  while (prefix < shorter && before[prefix] == after[prefix]) {
    if ((prefix & 0x3ff) == 0) throwIfCancelled(token);
    ++prefix;
  }
  std::size_t suffix = 0;
  while (suffix < shorter - prefix && before[before.size() - 1 - suffix] ==
                                          after[after.size() - 1 - suffix]) {
    if ((suffix & 0x3ff) == 0) throwIfCancelled(token);
    ++suffix;
  }
  if (prefix == before.size() && prefix == after.size()) return delta;
  const std::size_t deleted = before.size() - prefix - suffix;
  if (prefix > kMaxUinteger || deleted > kMaxUinteger) return std::nullopt;
  lsp::SemanticTokensEdit edit;
  edit.start = static_cast<lsp::Uint>(prefix);
  edit.deleteCount = static_cast<lsp::Uint>(deleted);
  if (after.size() - suffix > prefix)
    edit.data.emplace(after.begin() + static_cast<std::ptrdiff_t>(prefix),
                      after.end() - static_cast<std::ptrdiff_t>(suffix));
  delta.edits.push_back(std::move(edit));
  return delta;
}

[[nodiscard]] TextOffset text_end(const Document& document) {
  return static_cast<TextOffset>(document.textDocument().getText().size());
}

}  // namespace

std::span<const std::string_view> AbstractSemanticTokenProvider::tokenTypes()
    const {
  return kSemanticTokenTypes;
}

std::span<const std::string_view>
AbstractSemanticTokenProvider::tokenModifiers() const {
  return kSemanticTokenModifiers;
}

lsp::SemanticTokensOptions
AbstractSemanticTokenProvider::semanticTokensOptions() const {
  lsp::SemanticTokensOptions options;
  for (const std::string_view name : tokenTypes())
    options.legend.tokenTypes.emplace_back(name);
  for (const std::string_view name : tokenModifiers())
    options.legend.tokenModifiers.emplace_back(name);
  lsp::SemanticTokensFullDelta full;
  full.delta = false;
  options.full = std::move(full);
  options.range = true;
  return options;
}

std::optional<std::uint32_t> AbstractSemanticTokenProvider::tokenType(
    std::string_view name) const {
  const std::span<const std::string_view> types = tokenTypes();
  const auto at = std::ranges::find(types, name);
  if (at == types.end()) return std::nullopt;
  return static_cast<std::uint32_t>(at - types.begin());
}

std::uint32_t AbstractSemanticTokenProvider::tokenModifier(
    std::string_view name) const {
  const std::span<const std::string_view> modifiers = tokenModifiers();
  const auto at = std::ranges::find(modifiers, name);
  // A bit per modifier, below the protocol's 2^31: a modifier past the 31st
  // has no bit to stand for it.
  const auto index = at - modifiers.begin();
  if (at == modifiers.end() || index >= 31) return 0;
  return std::uint32_t{1} << index;
}

lsp::SemanticTokens AbstractSemanticTokenProvider::semanticHighlight(
    const Document& document, const lsp::SemanticTokensParams&,
    const CancellationToken& token) const {
  lsp::SemanticTokens answer;
  answer.data = encode(document, 0, text_end(document), token);
  if (answersDelta()) (void)keep(document, answer, token);
  return answer;
}

lsp::SemanticTokens AbstractSemanticTokenProvider::semanticHighlightRange(
    const Document& document, const lsp::SemanticTokensRangeParams& params,
    const CancellationToken& token) const {
  const TextDocument& text = document.textDocument();
  lsp::SemanticTokens answer;
  answer.data =
      encode(document, text.offsetAt(fromLsp(params.range.start), token),
             text.offsetAt(fromLsp(params.range.end), token), token);
  return answer;
}

lsp::OneOf<lsp::SemanticTokens, lsp::SemanticTokensDelta>
AbstractSemanticTokenProvider::semanticHighlightDelta(
    const Document& document, const lsp::SemanticTokensDeltaParams& params,
    const CancellationToken& token) const {
  lsp::SemanticTokens answer;
  answer.data = encode(document, 0, text_end(document), token);
  if (auto delta = keep(document, answer, token, params.previousResultId)) {
    delta->resultId = std::move(answer.resultId);
    return std::move(*delta);
  }
  return answer;
}

void AbstractSemanticTokenProvider::didClose(const Document& document) const {
  const std::scoped_lock lock(_mutex);
  _answers.erase(document.uri);
}

std::vector<lsp::Uint> AbstractSemanticTokenProvider::encode(
    const Document& document, TextOffset begin, TextOffset end,
    const CancellationToken& token) const {
  throwIfCancelled(token);
  std::vector<SemanticToken> tokens;
  computeHighlighting(
      document, begin, end,
      [&](SemanticToken accepted) {
        throwIfCancelled(token);
        // A token touches the window when it neither ends before it nor
        // starts after it; one cut by the edge is coloured whole.
        if (accepted.end > accepted.begin && accepted.begin < end &&
            accepted.end > begin)
          tokens.push_back(accepted);
      },
      token);
  // Declarations, references and leaves usually end in two ordered runs.
  // Stable merges keep the first accepted token on ties.
  const auto before = [&](const SemanticToken& a, const SemanticToken& b) {
    throwIfCancelled(token);
    if (a.begin != b.begin) return a.begin < b.begin;
    return a.end > b.end;
  };
  const auto sortedTail = [&](auto last) {
    if (last != tokens.begin()) --last;
    while (last != tokens.begin() && !before(*last, *(last - 1))) --last;
    return last;
  };
  const auto tail = sortedTail(tokens.end());
  const auto middle = sortedTail(tail);
  std::ranges::stable_sort(tokens.begin(), middle, before);
  std::ranges::inplace_merge(tokens.begin(), middle, tail, before);
  std::ranges::inplace_merge(tokens, tail, before);
  throwIfCancelled(token);

  std::vector<lsp::Uint> data;
  if (tokens.empty()) return data;
  data.reserve(tokens.size() * kTokenWidth);
  TextDocument::Cursor cursor(document.textDocument(), tokens.front().begin,
                              token);
  lsp::Uint prevLine = 0;
  lsp::Uint prevChar = 0;
  // The end of the last token sent. Zero is the right start: nothing can
  // begin before the first byte, so the first token is never dropped by it.
  TextOffset emitted = 0;
  for (const SemanticToken& t : tokens) {
    throwIfCancelled(token);
    if (t.begin < emitted) continue;
    emit(data, cursor, prevLine, prevChar, t, token);
    emitted = t.end;
  }
  return data;
}

bool AbstractSemanticTokenProvider::answersDelta() const {
  const lsp::SemanticTokensOptions options = semanticTokensOptions();
  if (!options.full.has_value()) return false;
  const auto* const full =
      std::get_if<lsp::SemanticTokensFullDelta>(&*options.full);
  return full != nullptr && full->delta.value_or(false);
}

std::optional<lsp::SemanticTokensDelta> AbstractSemanticTokenProvider::keep(
    const Document& document, lsp::SemanticTokens& answer,
    const CancellationToken& token, std::string_view previousId) const {
  throwIfCancelled(token);
  answer.resultId = std::to_string(++last_result_id);
  if (!document.isOpen) return std::nullopt;

  std::shared_ptr<const Tokens> base;
  if (!previousId.empty()) {
    const std::scoped_lock lock(_mutex);
    if (const auto held = _answers.find(document.uri);
        held != _answers.end() && held->second.id == previousId)
      base = held->second.data;
  }

  // Compare, copy and release large buffers outside the lock.
  std::optional<lsp::SemanticTokensDelta> delta;
  if (base) delta = edits_between(*base, answer.data, token);
  auto kept = delta ? std::make_shared<const Tokens>(std::move(answer.data))
                    : std::make_shared<const Tokens>(answer.data);
  const std::scoped_lock lock(_mutex);
  throwIfCancelled(token);
  Answer& last = _answers[document.uri];
  last.id = *answer.resultId;
  last.data.swap(kept);
  return delta;
}

}  // namespace cursiv
