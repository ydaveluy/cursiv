#include "cursiv/workspace/TextDocument.hpp"

#include <algorithm>
#include <atomic>
#include <bit>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <limits>
#include <mutex>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "cursiv/text/ByteLanes.hpp"
#include "cursiv/text/Position.hpp"
#include "cursiv/text/TextOffset.hpp"
#include "cursiv/utils/LazyIndex.hpp"
#include "cursiv/utils/Utf8.hpp"

namespace cursiv {

namespace {

constexpr std::uint64_t kOnes = 0x0101010101010101ull;
constexpr std::uint64_t kHighs = 0x8080808080808080ull;

// A byte of the word is zero exactly where its own subtraction borrows into a
// high bit the byte did not carry: eight bytes tested against one value at a
// stroke.
[[nodiscard]] constexpr std::uint64_t zero_byte(std::uint64_t w) noexcept {
  return (w - kOnes) & ~w & kHighs;
}

[[nodiscard]] inline std::uint64_t load_word(const char* p) noexcept {
  std::uint64_t w = 0;
  std::memcpy(&w, p, 8);
  return w;
}

// The UTF-16 units eight bytes of well-formed UTF-8 carry: every byte that
// leads a sequence counts one, and a four-byte lead counts a second for its
// low surrogate. On ill-formed bytes it answers nothing an editor would.
[[nodiscard]] inline std::uint32_t utf16_in_word(std::uint64_t w) noexcept {
  const std::uint64_t tail = w & ~(w << 1U) & kHighs;
  const std::uint64_t wide = zero_byte((w ^ (kOnes * 0xF0U)) & (kOnes * 0xF8U));
  return 8U - static_cast<std::uint32_t>(std::popcount(tail)) +
         static_cast<std::uint32_t>(std::popcount(wide));
}

}  // namespace

TextDocument& TextDocument::operator=(TextDocument&& o) noexcept {
  if (this == &o) return *this;
  _uri = std::move(o._uri);
  _languageId = std::move(o._languageId);
  _version = o._version;
  {
    const std::scoped_lock lock(_lineIndexMutex);
    _text = std::move(o._text);
    _lines = std::move(o._lines);
    _marks = std::move(o._marks);
    _lineIndexReady.store(o._lineIndexReady.load(std::memory_order_relaxed),
                          std::memory_order_release);
  }
  o.setText({});
  return *this;
}

TextDocument TextDocument::create(std::string uri, std::string languageId,
                                  std::int32_t version, std::string text) {
  TextDocument d;
  d._uri = std::move(uri);
  d._languageId = std::move(languageId);
  d._version = version;
  d.setText(std::move(text));
  return d;
}

TextDocument& TextDocument::update(
    TextDocument& document,
    std::span<const TextDocumentContentChangeEvent> changes,
    std::int32_t version) {
  for (const TextDocumentContentChangeEvent& c : changes) {
    if (!c.range.has_value()) {
      document.setText(c.text);
      continue;
    }
    // An inverted range is straightened, never shrunk to an insertion.
    std::size_t from = document.offsetAt(c.range->start, kNoCancel);
    std::size_t to = document.offsetAt(c.range->end, kNoCancel);
    if (to < from) std::swap(from, to);
    document.replaceText(from, to, c.text);
  }
  document._version = version;
  return document;
}

std::string TextDocument::applyEdits(const TextDocument& document,
                                     std::span<const TextEdit> edits,
                                     const CancellationToken& token) {
  throwIfCancelled(token);
  struct Edit {
    Position start;
    std::size_t from;
    std::size_t to;
    std::string_view text;
  };
  std::vector<Edit> order;
  order.reserve(edits.size());
  for (const TextEdit& e : edits) {
    throwIfCancelled(token);
    Range range = e.range;
    if (range.end < range.start) std::swap(range.start, range.end);
    order.emplace_back(range.start, document.offsetAt(range.start, token),
                       document.offsetAt(range.end, token), e.newText);
  }
  // Ascending stable sort: two insertions at the same point stay in array
  // order. The result is then laid down front to back, every byte once.
  if (const auto before =
          [&](const Edit& a, const Edit& b) {
            throwIfCancelled(token);
            return a.start < b.start;
          };
      !std::ranges::is_sorted(order, before))
    std::ranges::stable_sort(order, before);
  const std::string_view text = document._text;
  std::string out;
  out.reserve(text.size());
  std::size_t kept = 0;
  for (const Edit& e : order) {
    throwIfCancelled(token);
    // Touching is legal; overlapping edits would corrupt the original offsets.
    if (e.from < kept)
      throw std::invalid_argument("cursiv: overlapping text edits");
    out.append(text.substr(kept, e.from - kept));
    out.append(e.text);
    kept = e.to;
  }
  out.append(text.substr(kept));
  return out;
}

std::string_view TextDocument::getText(const Range& range,
                                       const CancellationToken& token) const {
  std::size_t from = offsetAt(range.start, token);
  std::size_t to = offsetAt(range.end, token);
  if (to < from) std::swap(from, to);
  return std::string_view(_text).substr(from, to - from);
}

// One line per byte and one more: every line number, and the next, fits in
// 32 bits.
static_assert(kMaxDocument + 1 <= std::numeric_limits<std::uint32_t>::max());

std::uint32_t TextDocument::lineCount(const CancellationToken& token) const {
  ensureLineIndex(token);
  return static_cast<std::uint32_t>(_lines.size());
}

Position TextDocument::positionAt(TextOffset offset,
                                  const CancellationToken& token) const {
  return Cursor(*this, offset, token).positionAt(offset);
}

TextOffset TextDocument::offsetAt(const Position& position,
                                  const CancellationToken& token) const {
  ensureLineIndex(token);
  if (position.line >= _lines.size()) return size();
  const auto [begin, ascii, wellFormed] = _lines[position.line];
  const TextOffset end = lineEnd(position.line);
  // A line never counts more UTF-16 units than bytes: a column at its byte
  // length or past it is its end, and one on an ASCII line is a byte count.
  if (position.character >= end - begin) return end;
  if (ascii) return static_cast<TextOffset>(begin + position.character);
  TextOffset at = begin;
  std::uint32_t units = 0;
  // A unit takes at most three bytes: a column that fits in the line's first
  // block is counted from its start, with no marks.
  if (position.character > kMarkSpan / 3) {
    const std::span<const Mark> marks = marksOf(position.line);
    if (const auto after = std::ranges::upper_bound(marks, position.character,
                                                    {}, &Mark::units);
        after != marks.begin()) {
      at = std::prev(after)->at;
      units = std::prev(after)->units;
    }
  }
  (void)advanceUtf16(at, end, wellFormed, position.character - units);
  return at;
}

Range TextDocument::rangeAt(TextOffset begin, TextOffset end,
                            const CancellationToken& token) const {
  // The end is mostly on the line of the start or the next one, which the
  // cursor reaches without a second search.
  Cursor cursor(*this, begin, token);
  const Position from = cursor.positionAt(begin);
  return {from, end < begin ? from : cursor.positionAt(end)};
}

void TextDocument::setText(std::string text) {
  // Every offset into the text is a `TextOffset`: a longer one is refused
  // before it replaces the current one.
  if (text.size() > kMaxDocument)
    throw std::overflow_error(
        "cursiv: document exceeds the size limit, just under 4 GiB");
  // Under the same lock the index is built with: a read action runs on many
  // threads, and dropping the table is a write to it like any other.
  const std::scoped_lock lock(_lineIndexMutex);
  _text = std::move(text);
  dropLineIndex();
}

void TextDocument::replaceText(std::size_t from, std::size_t to,
                               std::string_view text) {
  if (text.size() > kMaxDocument - (_text.size() - (to - from)))
    throw std::overflow_error(
        "cursiv: document exceeds the size limit, just under 4 GiB");
  const std::scoped_lock lock(_lineIndexMutex);
  _text.replace(from, to - from, text);
  if (!_lineIndexReady.load(std::memory_order_relaxed)) return;
  // An index that cannot follow is built again on the next question.
  try {
    patchLineIndex(static_cast<TextOffset>(from), static_cast<TextOffset>(to),
                   static_cast<TextOffset>(text.size()));
  } catch (...) {
    dropLineIndex();
  }
}

// Rescans from the line holding `from` (the one before, after a `\r`) to the
// first old line start past `to`; the later lines move by the length change.
void TextDocument::patchLineIndex(TextOffset from, TextOffset to,
                                  TextOffset inserted) {
  _marks.clear();
  const auto line = [&](std::size_t index) {
    return _lines.begin() + static_cast<std::ptrdiff_t>(index);
  };
  std::size_t first = lineOf(from);
  if (first > 0 && _lines[first].start == from && _text[from - 1] == '\r')
    --first;
  const auto next = static_cast<std::size_t>(
      std::ranges::upper_bound(line(first), _lines.end(), to, {},
                               &Line::start) -
      _lines.begin());
  const auto moved = [&](TextOffset start) {
    return start - to + from + inserted;
  };
  const bool last = next == _lines.size();
  std::vector<Line> fresh;
  scanLines(_lines[first].start, last ? size() : moved(_lines[next].start),
            last, fresh, kNoCancel);
  const std::size_t after = first + fresh.size();
  if (after > next)
    _lines.insert(line(next), after - next, {});
  else
    _lines.erase(line(after), line(next));
  std::ranges::copy(fresh, line(first));
  if (inserted != to - from)
    for (Line& later : std::span(_lines).subspan(after))
      later.start = moved(later.start);
}

void TextDocument::dropLineIndex() {
  _lines.clear();
  _marks.clear();
  _lineIndexReady.store(false, std::memory_order_release);
}

std::uint32_t TextDocument::advanceUtf16(TextOffset& from, TextOffset to,
                                         bool wellFormed,
                                         std::uint32_t limit) const noexcept {
  std::uint32_t units = 0;
  TextOffset at = from;
  // A whole word only where it ends on a boundary: its last byte leads
  // nothing that runs past `to`, which a continuation byte after it would say.
  const char* const p = _text.data();
  if (wellFormed)
    while (to - at >= 8 &&
           (static_cast<unsigned char>(p[at + 8]) & 0xC0U) != 0x80U) {
      const auto step = utf16_in_word(load_word(p + at));
      if (step > limit - units) break;
      units += step;
      at += 8;
    }
  while (at < to && units < limit) {
    const detail::Utf8Step step = detail::utf8_step(p + at, _text.size() - at);
    units += step.units;
    at = static_cast<TextOffset>(at + step.bytes);
  }
  from = at;
  return units;
}

std::span<const TextDocument::Mark> TextDocument::marksOf(
    std::uint32_t line) const {
  const TextOffset start = _lines[line].start;
  const TextOffset end = lineEnd(line);
  if (end - start <= kMarkSpan) return {};
  const std::scoped_lock lock(_lineIndexMutex);
  auto [row, fresh] = _marks.try_emplace(line);
  if (fresh) {
    TextOffset at = start;
    std::uint32_t units = 0;
    row->second.reserve((end - start) / kMarkSpan);
    // A mark every `kMarkSpan` bytes short of the end, never an offset past it.
    for (TextOffset next = start; end - next > kMarkSpan;) {
      next += kMarkSpan;
      units += advanceUtf16(at, next, _lines[line].wellFormed);
      row->second.push_back({at, units});
    }
  }
  return row->second;
}

std::uint32_t TextDocument::columnAt(std::uint32_t line, TextOffset& from,
                                     std::uint32_t units, TextOffset to) const {
  if (to - from > kMarkSpan) {
    const std::span<const Mark> marks = marksOf(line);
    if (const auto after = std::ranges::upper_bound(marks, to, {}, &Mark::at);
        after != marks.begin() && std::prev(after)->at > from) {
      from = std::prev(after)->at;
      units = std::prev(after)->units;
    }
  }
  return units + advanceUtf16(from, to, _lines[line].wellFormed);
}

void TextDocument::ensureLineIndex(const CancellationToken& token) const {
  detail::ensure_index(_lineIndexReady, _lineIndexMutex, token, [&] {
    _lines.clear();
    scanLines(0, size(), true, _lines, token);
  });
}

void TextDocument::scanLines(TextOffset from, TextOffset to, bool last,
                             std::vector<Line>& lines,
                             const CancellationToken& token) const {
  const char* const p = _text.data();
  unsigned high = 0;
  struct BreakBlock {
    TextOffset at;
    unsigned breaks;
    unsigned highBytes;
  };
  const auto nextBlock = [&](TextOffset at, TextOffset limit) -> BreakBlock {
#if defined(__SSE2__) || defined(__wasm_simd128__)
    for (; limit - at >= 16; at += 16) {
      const auto bytes = detail::load_lanes(p + at);
      const unsigned breaks =
          detail::lane_bits((bytes == '\r') | (bytes == '\n'));
      const unsigned highBytes = detail::lane_bits(bytes);
      if (breaks) return {at, breaks, highBytes};
      high |= highBytes;
    }
#else
    for (; limit - at >= 8; at += 8) {
      const std::uint64_t w = load_word(p + at);
      if ((zero_byte(w ^ (kOnes * '\n')) | zero_byte(w ^ (kOnes * '\r'))) != 0)
        break;
      high |= (w & kHighs) != 0;
    }
#endif
    for (; at < limit && p[at] != '\n' && p[at] != '\r'; ++at)
      high |= static_cast<unsigned char>(p[at]) & 0x80u;
    return {at, 1, 0};
  };
  TextOffset start = from;
  const auto endLine = [&](TextOffset end) {
    // Only lines with a high byte need UTF-8 validation.
    const bool ascii = high == 0;
    lines.push_back(
        {start, ascii,
         ascii || detail::utf8_well_formed({p + start, end - start}, token)});
    high = 0;
  };
  constexpr TextOffset kBlockSize = 16 * 1024;
  TextOffset limit = from;
  for (TextOffset at = from; at < to;) {
    if (at >= limit) {
      throwIfCancelled(token);
      limit = at + std::min(to - at, kBlockSize);
    }
    auto [base, breaks, highBytes] = nextBlock(at, limit);
    if (base == limit) {
      at = limit;
      continue;
    }
    do {
      const unsigned first = std::countr_zero(breaks);
      const unsigned before = (1u << first) - 1;
      const TextOffset brk = base + first;
      breaks &= breaks - 1;
      high |= highBytes & before;
      endLine(brk);
      at = brk + 1;
      if (p[brk] == '\r' && at < to && p[at] == '\n') {
        breaks &= ~(2u << first);  // Consume the LF if it is in this block.
        ++at;
      }
      if (!last && at == to) return;
      start = at;
      highBytes &= ~before;
    } while (breaks);
  }
  endLine(to);
}

TextOffset TextDocument::lineEnd(std::uint32_t line) const noexcept {
  const TextOffset start = _lines[line].start;
  TextOffset end = line + 1 < _lines.size() ? _lines[line + 1].start : size();
  if (end > start && _text[end - 1] == '\n') --end;
  if (end > start && _text[end - 1] == '\r') --end;
  return end;
}

// The line is the entry before the first start past the offset. A galloping
// search from the offset's guess, then bisection, so one long line before many
// short ones stays cheap.
std::uint32_t TextDocument::lineOf(TextOffset clamped) const noexcept {
  std::size_t lo = 0;
  std::size_t hi = _lines.size();
  if (hi > 2 && !_text.empty()) {
    const std::size_t guess = std::min<std::size_t>(
        hi - 1, static_cast<std::size_t>(std::uint64_t{clamped} * (hi - 1) /
                                         _text.size()));
    std::size_t step = 1;
    if (_lines[guess].start <= clamped) {
      lo = guess;
      while (lo + step < hi && _lines[lo + step].start <= clamped) {
        lo += step;
        step <<= 1;
      }
      hi = std::min(hi, lo + step);
    } else {
      hi = guess;
      while (hi > step && _lines[hi - step].start > clamped) {
        hi -= step;
        step <<= 1;
      }
      lo = hi > step ? hi - step : 0;
    }
  }
  const std::span lines = std::span(_lines).subspan(lo, hi - lo);
  const auto after = std::ranges::upper_bound(lines, clamped, {}, &Line::start);
  return static_cast<std::uint32_t>(lo + (after - lines.begin()) - 1);
}

TextDocument::Cursor::Cursor(const TextDocument& document, TextOffset first,
                             const CancellationToken& token)
    : _document(document) {
  _document.ensureLineIndex(token);
  _lastOffset = std::min(first, _document.size());
  _line = _document.lineOf(_lastOffset);
  selectLine();
}

Position TextDocument::Cursor::positionAt(TextOffset offset) {
  offset = std::min(offset, _document.size());
  assert(offset >= _lastOffset);
  _lastOffset = offset;
  if (crossesLine(offset)) {
    ++_line;
    // Adjacent tokens stay on this or the next line; a sparse jump searches.
    if (crossesLine(offset)) _line = _document.lineOf(offset);
    selectLine();
  }
  return onLine(std::min(offset, _lineEnd));
}

bool TextDocument::Cursor::crossesLine(TextOffset offset) const noexcept {
  const auto& lines = _document._lines;
  return _line + 1 < lines.size() && lines[_line + 1].start <= offset;
}

Position TextDocument::Cursor::lineEnd() {
  // A requested offset inside CRLF can be past the content end already.
  _lastOffset = std::max(_lastOffset, _lineEnd);
  return onLine(_lineEnd);
}

Position TextDocument::Cursor::nextLine() {
  assert(_line + 1 < _document._lines.size());
  return positionAt(_document._lines[_line + 1].start);
}

Position TextDocument::Cursor::onLine(TextOffset at) {
  if (_ascii) return {_line, at - _document._lines[_line].start};
  // positionAt counts a whole scalar/replacement when the requested offset
  // lies inside it. Keep the decoder's boundary, which can be past `at`, so
  // the next offset inside that same scalar does not count it again.
  if (at > _decodedAt)
    _character = _document.columnAt(_line, _decodedAt, _character, at);
  return {_line, _character};
}

void TextDocument::Cursor::selectLine() {
  _lineEnd = _document.lineEnd(_line);
  _ascii = _document._lines[_line].ascii;
  _decodedAt = _document._lines[_line].start;
  _character = 0;
}

}  // namespace cursiv
