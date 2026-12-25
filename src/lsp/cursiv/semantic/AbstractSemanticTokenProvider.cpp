#include "cursiv/semantic/AbstractSemanticTokenProvider.hpp"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "cursiv/execution/TaskScheduler.hpp"
#include "cursiv/protocol/Types.hpp"
#include "cursiv/services/CoreServices.hpp"
#include "cursiv/services/SharedCoreServices.hpp"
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
constexpr std::uint32_t kMaxUinteger = 0x7FFFFFFFu;

// The five wire integers: `deltaLine` from the previous token's line,
// `deltaStart` from its column but only on the same line. Callers present
// tokens in source order, never overlapping.
void encode_token(std::vector<std::uint32_t>& data, std::uint32_t& prevLine,
                  std::uint32_t& prevChar, std::uint32_t line,
                  std::uint32_t start, std::uint32_t stop,
                  const SemanticToken& token) {
  if (stop <= start) return;
  const std::uint32_t deltaLine = line - prevLine;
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
void emit(std::vector<std::uint32_t>& data, TextDocument::Cursor& cursor,
          std::uint32_t& prevLine, std::uint32_t& prevChar,
          const SemanticToken& token, const CancellationToken& cancel) {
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

// The least text one task colours.
constexpr std::size_t kSliceBytes = 16 * 1024;

// The one edit that turns `before` into `after`, between their common prefix
// and suffix; none when equal. Nothing when the protocol cannot express the
// edit's start or count: the whole answer goes instead.
[[nodiscard]] std::optional<lsp::SemanticTokensDelta> edits_between(
    const std::vector<std::uint32_t>& before,
    const std::vector<std::uint32_t>& after, const CancellationToken& token) {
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
  edit.start = static_cast<std::uint32_t>(prefix);
  edit.deleteCount = static_cast<std::uint32_t>(deleted);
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
  return lsp::SemanticTokenTypes::kValues;
}

std::span<const std::string_view>
AbstractSemanticTokenProvider::tokenModifiers() const {
  return lsp::SemanticTokenModifiers::kValues;
}

lsp::SemanticTokensOptions
AbstractSemanticTokenProvider::semanticTokensOptions() const {
  lsp::SemanticTokensOptions options;
  for (const std::string_view name : tokenTypes())
    options.legend.tokenTypes.emplace_back(name);
  for (const std::string_view name : tokenModifiers())
    options.legend.tokenModifiers.emplace_back(name);
  lsp::SemanticTokensFullDelta full;
  full.delta = true;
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
  (void)keep(document, answer, token);
  return answer;
}

lsp::SemanticTokens AbstractSemanticTokenProvider::semanticHighlightRange(
    const Document& document, const lsp::SemanticTokensRangeParams& params,
    const CancellationToken& token) const {
  const TextDocument& text = document.textDocument();
  lsp::SemanticTokens answer;
  answer.data = encode(document, text.offsetAt(params.range.start, token),
                       text.offsetAt(params.range.end, token), token);
  return answer;
}

std::variant<lsp::SemanticTokens, lsp::SemanticTokensDelta>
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

std::vector<std::uint32_t> AbstractSemanticTokenProvider::encode(
    const Document& document, TextOffset begin, TextOffset end,
    const CancellationToken& token) const {
  throwIfCancelled(token);
  // A slice keeps the tokens that start in it, and the first one those the
  // window cuts too: joined, the sorted slices are in source order.
  const std::string_view text = document.textDocument().getText().substr(
      begin, end > begin ? end - begin : 0);
  TaskScheduler& scheduler = *document.language->shared().taskScheduler;
  // A few slices per thread, however long the text: each one may visit the
  // whole block it is in.
  const std::size_t sliceBytes =
      std::max(kSliceBytes, text.size() / (4 * (scheduler.workerCount() + 1)));
  std::vector<std::vector<SemanticToken>> slices(
      TaskScheduler::runCount(text.size(), sliceBytes));
  scheduler.parallelFor(
      token, std::span(text), sliceBytes,
      [&](std::span<const char> run, std::size_t index) {
        const auto from =
            begin + static_cast<TextOffset>(run.data() - text.data());
        const auto to = from + static_cast<TextOffset>(run.size());
        std::vector<SemanticToken>& tokens = slices[index];
        computeHighlighting(
            document, from, to,
            [&](SemanticToken accepted) {
              throwIfCancelled(token);
              if (accepted.end > std::max(accepted.begin, from) &&
                  accepted.begin < to && (index == 0 || accepted.begin >= from))
                tokens.push_back(accepted);
            },
            token);
        // Stable: the first accepted token comes first on ties.
        std::ranges::stable_sort(
            tokens, [](const SemanticToken& a, const SemanticToken& b) {
              return a.begin != b.begin ? a.begin < b.begin : a.end > b.end;
            });
      });
  throwIfCancelled(token);

  std::vector<std::uint32_t> data;
  auto tokens = slices | std::views::join;
  if (tokens.empty()) return data;
  std::size_t count = 0;
  for (const auto& slice : slices) count += slice.size();
  data.reserve(count * kTokenWidth);
  TextDocument::Cursor cursor(document.textDocument(), tokens.front().begin,
                              token);
  std::uint32_t prevLine = 0;
  std::uint32_t prevChar = 0;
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
