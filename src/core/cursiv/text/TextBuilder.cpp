#include "cursiv/text/TextBuilder.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <functional>
#include <string>
#include <utility>

#include "cursiv/syntax-tree/CstNodeView.hpp"
#include "cursiv/syntax-tree/CstUtils.hpp"
#include "cursiv/text/TextOffset.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/TextDocument.hpp"

namespace cursiv {

namespace {

// A sign and nineteen digits, or twenty digits.
constexpr std::size_t kLongestNumber = 20;

// What a line drops at its end; a region leaves line ends out at its edges too.
constexpr std::string_view kBlanks = " \t\v\f\r";
constexpr std::string_view kInvisible = " \t\v\f\r\n";

}  // namespace

std::string TextBuilder::cutFrom(std::size_t at) {
  std::string cut = _text.substr(at);
  _text.resize(at);
  _started = !_text.empty() && _text.back() != '\n';
  // Drops the regions that start in the cut text, an open one waiting again for
  // its first character; those that ran past the cut end at its last visible
  // character.
  while (!_regions.empty() && _regions.back().begin >= at) _regions.pop_back();
  for (OpenRegion& open : _open)
    if (open.region != kNoRegion && open.region >= _regions.size())
      open.region = kNoRegion;
  if (_regions.empty()) return cut;
  const std::size_t end = _text.find_last_not_of(kInvisible) + 1;
  for (auto r = _regions.size() - 1; r != kNoRegion; r = _regions[r].parent)
    _regions[r].end = std::min(_regions[r].end, end);
  return cut;
}

std::string TextBuilder::take() {
  while (!_open.empty()) closeRegion();
  if (_trace != nullptr) {
    const TextDocument target = TextDocument::create({}, {}, 0, _text);
    std::vector<std::string_view> uris(_sources.size());
    for (const auto& [uri, index] : _sources) uris[index] = uri;
    // Sources are listed as regions first name them.
    std::vector<std::size_t> listed(uris.size(), kNoRegion);
    TextTrace trace;
    // The region last added and those it is in, from the outermost.
    std::vector<std::pair<std::size_t, TraceRegion*>> path;
    for (std::size_t r = 0; r < _regions.size(); ++r) {
      const WrittenRegion& written = _regions[r];
      while (!path.empty() && path.back().first != written.parent)
        path.pop_back();
      std::size_t& source = listed[written.source];
      if (source == kNoRegion) {
        source = trace.sources.size();
        trace.sources.emplace_back(uris[written.source]);
      }
      const auto begin = static_cast<TextOffset>(written.begin);
      const auto end = static_cast<TextOffset>(written.end);
      auto& siblings =
          path.empty() ? trace.regions : path.back().second->children;
      siblings.push_back({source,
                          written.sourceSpan,
                          written.sourceRange,
                          {begin, end},
                          target.rangeAt(begin, end, kNoCancel),
                          {}});
      path.emplace_back(r, &siblings.back());
    }
    *_trace = std::move(trace);
  }
  _trace = nullptr;
  _regions.clear();
  _sources.clear();
  _started = false;
  return std::exchange(_text, {});
}

bool TextBuilder::openRegion(const AstNode& node, std::string_view member,
                             std::size_t index) {
  if (_trace == nullptr) return false;
  const Document* const document = node.getDocument();
  if (document == nullptr) return false;
  const CstNodeView at =
      member.empty()
          ? cstNodeOf(node, document)
          : findNodeForProperty(node, member, kNoCancel, index, document);
  if (!at) return false;
  auto found = _sources.find(document->uri);
  if (found == _sources.end())
    found = _sources.try_emplace(document->uri, _sources.size()).first;
  _open.push_back(
      {found->second, TextRange{at.begin(), at.end()},
       document->textDocument().rangeAt(at.begin(), at.end(), kNoCancel),
       kNoRegion});
  return true;
}

void TextBuilder::startRegions(std::size_t begin) {
  auto first = _open.end();
  while (first != _open.begin() && std::prev(first)->region == kNoRegion)
    --first;
  std::size_t parent =
      first == _open.begin() ? kNoRegion : std::prev(first)->region;
  for (auto open = first; open != _open.end(); ++open) {
    _regions.push_back({parent, open->source, open->sourceSpan,
                        open->sourceRange, begin, begin});
    parent = open->region = _regions.size() - 1;
  }
}

void TextBuilder::closeRegion() noexcept {
  if (_open.empty()) return;
  const OpenRegion open = _open.back();
  _open.pop_back();
  if (open.region != kNoRegion)
    _regions[open.region].end = _text.find_last_not_of(kInvisible) + 1;
}

void TextBuilder::append(std::string_view piece) {
  if (!_open.empty() && _open.back().region == kNoRegion)
    if (const auto visible = piece.find_first_not_of(kBlanks);
        visible != std::string_view::npos)
      startRegions(_text.size() + visible);
  _text += piece;
}

bool TextBuilder::holds(std::string_view text) const noexcept {
  return std::less_equal<>()(_text.data(), text.data()) &&
         std::less<>()(text.data(), _text.data() + _text.size());
}

void TextBuilder::addText(std::string_view text) {
  for (auto end = text.find('\n'); end != std::string_view::npos;
       end = text.find('\n')) {
    startLine();
    append(text.substr(0, end));
    endLine();
    text.remove_prefix(end + 1);
  }
  if (!text.empty()) {
    startLine();
    append(text);
  }
}

void TextBuilder::addNumber(long long value) {
  std::array<char, kLongestNumber> digits;
  const auto end =
      std::to_chars(digits.data(), digits.data() + digits.size(), value).ptr;
  addText(std::string_view(digits.data(), end));
}

void TextBuilder::addNumber(unsigned long long value) {
  std::array<char, kLongestNumber> digits;
  const auto end =
      std::to_chars(digits.data(), digits.data() + digits.size(), value).ptr;
  addText(std::string_view(digits.data(), end));
}

void TextBuilder::startLine() {
  if (_started) return;
  _started = true;
  if (_indent != 0) _text.append(std::min(_indent, _options.maxIndent), ' ');
}

void TextBuilder::endLine() {
  // No blanks at the end of a line: `npos + 1` is a line of blanks only.
  _text.resize(_text.find_last_not_of(kBlanks) + 1);
  _text += '\n';
  _started = false;
}

}  // namespace cursiv
