#include "cursiv/engine/ast/AstBuilder.hpp"

#include <algorithm>
#include <bit>
#include <functional>
#include <iterator>
#include <utility>

#include "cursiv/engine/parser/Language.hpp"
#include "cursiv/engine/parser/Machine.hpp"
#include "cursiv/syntax-tree/AstBuildError.hpp"
#include "cursiv/syntax-tree/ParseDiagnostic.hpp"
#include "cursiv/utils/CaseFold.hpp"

namespace cursiv::engine {

namespace {

// Thrown at the record that shows a tape these tables did not write.
struct BrokenTape {
  NodeId id;
};

// Takes the first node from `item` up to `end` that no write names yet and
// whose class `fits`; null where there is none.
template <class Fits>
AstNode* claim(Pending* item, const Pending* end, Fits fits) {
  for (; item != end; ++item)
    if (item->action == kNoAction && item->node != nullptr &&
        fits(item->node->type))
      return std::exchange(item->node, nullptr);
  return nullptr;
}

}  // namespace

struct AstBuilder::Reading {
  CstRun unused;
  Machine machine;
  Reading(const Tables& tables, std::string_view source,
          const CancellationToken& stop)
      : machine(tables, source, unused, stop) {}
};

AstBuilder::AstBuilder(const AstTables& tables, ParseResult& result,
                       const CancellationToken& cancelToken)
    : tables(tables),
      out(result, *tables.meta),
      cst(out.cst()),
      repaired(cst.recovered()),
      stop(cancelToken) {
  _small[0] = {kNoNode, kNoAction, detail::kNoIndex, nullptr};
}

AstBuilder::~AstBuilder() {
  if (_base != _small) delete[] _base;
}

void AstBuilder::grow(std::size_t extra) {
  const auto depth = static_cast<std::size_t>(_top - _base);
  const auto capacity = std::bit_ceil(depth + extra);
  auto* const wider = new Pending[capacity];
  std::copy_n(_base, depth, wider);
  if (_base != _small) delete[] _base;
  _base = wider;
  _top = wider + depth;
  _limit = wider + capacity;
}

void AstBuilder::broken(NodeId id) const { throw BrokenTape{id}; }

ParseResult AstBuilder::build(const AstTables& tables, Cst&& tree,
                              const CancellationToken& cancelToken) {
  throwIfCancelled(cancelToken);
  ParseResult result(std::move(tree));
  {
    AstBuilder self(tables, result, cancelToken);
    const Cst& cst = self.cst;
    if (!cst.hasEntry()) {
      // A parse that reported its own faults has said why no tree stands.
      if (cst.diagnostics().empty()) {
        ParseDiagnostic nothing;
        nothing.kind = DiagnosticKind::ConversionError;
        nothing.message = "the entry rule matched nothing to build from";
        self.out.report(std::move(nothing));
      }
      self.out.finish(nullptr, AstBuildError::NoEntry);
      return result;
    }
    const NodeId root = cst.entryRoot();
    AstNode* value = nullptr;
    AstBuildError error = AstBuildError::None;
    try {
      const NodeId first = cst.subtreeBegin(root);
      // An extent that reaches past the tape's start wraps above the root.
      if (first > root) [[unlikely]]
        self.broken(root);
      const auto count = root - first + 1;
      self.out.reserve(count, count / 2);
      self.run(first, root);
      // The entry's node is the one value left.
      for (const Pending* left = self._base + 1; left != self._top; ++left)
        if (left->action == kNoAction && left->node != nullptr)
          value = left->node;
      if (value == nullptr) self.broken(root);
      if (!cst.accepted()) error = AstBuildError::NotAccepted;
    } catch (const BrokenTape& tape) {
      error = AstBuildError::MalformedCst;
      self.fail("the AST could not be materialised from this node", tape.id);
    }
    self.out.finish(value, error);
  }
  throwIfCancelled(cancelToken);
  return result;
}

NodeId AstBuilder::payload_below(NodeId id) const {
  NodeId only = kNoNode;
  for (const NodeId child : cst.reverseChildren(id)) {
    // Trivia and text a repair skipped are no value.
    if (cst[child].element() >= kSkippedElement) continue;
    if (only != kNoNode) return id;
    only = child;
  }
  return only != kNoNode ? only : id;
}

bool AstBuilder::parts(NodeId id, std::span<const std::string_view>& out,
                       bool forConverter) {
  _parts.clear();
  _gathering.clear();
  const auto texts = tables.texts;
  // A rule read inside whose conversion takes no input has no parts.
  const auto open = [&](NodeId record, bool reads, bool grouped,
                        bool needsMatch) {
    const CstNode& node = cst[record];
    if (record != id || node.subtreeSize != 1)
      _gathering.push_back({record, record - (node.subtreeSize - 1),
                            reads ? node.subtreeSize - 1 : 0, grouped,
                            needsMatch, _parts.size()});
    if (reads && node.subtreeSize == 1 && node.begin != node.end) {
      if (needsMatch && !node.hasMatchedText()) return false;
      _parts.push_back(cst.text(node));
    }
    return true;
  };
  if (!open(id, true, true, forConverter)) return false;
  for (NodeCount steps = 0; !_gathering.empty(); ++steps) {
    if (steps == kStopRecords) [[unlikely]] {
      throwIfCancelled(stop);
      steps = 0;
    }
    Gathering& at = _gathering.back();
    if (at.left == 0) {
      // Its parts are whole, the later first.
      auto first = _parts.begin() + static_cast<std::ptrdiff_t>(at.base);
      auto last = _parts.end();
      while (static_cast<std::size_t>(last - first) > 2 * kStopRecords) {
        std::swap_ranges(first, first + kStopRecords,
                         std::make_reverse_iterator(last));
        first += kStopRecords;
        last -= kStopRecords;
        throwIfCancelled(stop);
      }
      std::reverse(first, last);
      if (_gathering.size() == 1) break;
      // A rule read inside another is one part of it: converted where its
      // element converts text, else its own parts joined.
      const NodeId record = at.record;
      const std::size_t base = at.base;
      const std::span<const std::string_view> own =
          std::span(_parts).subspan(base);
      std::string_view text;
      if (at.grouped) {
        if (!texts[element(cst[record])].convert(*this, record, own, text))
          return false;
      } else {
        text = join(own);
      }
      const auto kept = at.kept;
      _gathering.pop_back();
      _parts.resize(base);
      _parts.push_back(text);
      // A text that lies within the one its join kept grows in that storage.
      if (auto& largest = _gathering.back().kept;
          !std::less{}(text.data(), kept.text.data()) &&
          !std::less{}(kept.text.data() + kept.text.size(),
                       text.data() + text.size()) &&
          text.size() > largest.text.size())
        largest = {kept.storage, text};
      continue;
    }
    const NodeId record = at.begin + at.left - 1;
    const CstNode& node = cst[record];
    // Trivia and text a repair skipped are no part.
    if (node.element() >= kSkippedElement) {
      --at.left;
      continue;
    }
    // Under a record whose text is read, a record with an element is a
    // token or the call of a rule: a call is one part, even one that read
    // nothing, and so is a token its terminal converts.
    const std::uint32_t named = element(node);
    const bool call = named != tables.elementCount &&
                      (node.subtreeSize != 1 || node.begin == node.end);
    const AstText text = texts ? texts[named] : AstText{};
    const bool converts = text.convert != nullptr && !text.joined;
    if (converts || (at.grouped && call)) {
      at.left -= node.subtreeSize;
      if (!open(record, text.reads, converts, at.forConverter || converts))
        return false;
      continue;
    }
    if (node.subtreeSize == 1 && node.begin != node.end) {
      if (at.forConverter && !node.hasMatchedText()) return false;
      _parts.push_back(cst.text(node));
    }
    --at.left;
  }
  out = _parts;
  return true;
}

std::string_view AstBuilder::join(std::span<const std::string_view> parts) {
  if (parts.empty()) return {};
  while (!parts.empty() && parts.front().empty()) parts = parts.subspan(1);
  if (parts.empty()) return "";
  while (parts.back().empty()) parts = parts.first(parts.size() - 1);
  if (parts.size() == 1) return parts.front();
  const auto source = cst.text();
  const char* first = parts.front().data();
  const char* end = source.data() + source.size();
  auto* const last = &_gathering.back().kept;
  if (std::less{}(first, source.data()) || !std::less{}(first, end))
    return out.keepText(parts, last);
  auto tail = source.substr(static_cast<std::size_t>(first - source.data()));
  for (const auto part : parts) {
    if (part.empty()) continue;
    if (part.data() != tail.data() || part.size() > tail.size())
      return out.keepText(parts, last);
    tail.remove_prefix(part.size());
  }
  return {first, static_cast<std::size_t>(tail.data() - first)};
}

bool AstBuilder::converted(NodeId id, std::string_view& out,
                           bool forConverter) {
  if (repaired && invented(id)) return false;
  const CstNode& node = cst[id];
  const AstText convert = tables.texts[element(node)];
  std::span<const std::string_view> all;
  std::string_view text;
  if (convert.reads && node.subtreeSize == 1 && node.hasMatchedText()) {
    text = cst.text(node);
  } else if (convert.tokens) {
    if (!joined(id, text, true)) return false;
  } else if (convert.reads && !parts(id, all, forConverter || !convert.joined))
    return false;
  if (!text.empty()) all = {&text, 1};
  return convert.convert(*this, id, all, out);
}

bool AstBuilder::value(NodeId id, const char* type, void* out) {
  if (repaired && invented(id)) return false;
  for (;;) {
    if (const AstValue* const held =
            tables.values ? &tables.values[element(cst[id])] : nullptr;
        held != nullptr && held->type == type)
      return held->read(*this, id, out);
    const NodeId below = payload(id);
    if (below == id) {
      fail("this text gives no value of the type its member takes", id);
      return false;
    }
    id = below;
  }
}

bool AstBuilder::folds(NodeId id) {
  if (tables.grammar == nullptr) return false;
  const GrammarFacts& g = *tables.grammar;
  bool read = false;
  for (NodeId at = cst.subtreeBegin(id); at <= id; ++at) {
    if ((at & (kStopRecords - 1)) == kStopRecords - 1) throwIfCancelled(stop);
    const CstNode& node = cst[at];
    if (node.subtreeSize != 1 || node.element() >= kSkippedElement ||
        node.begin == node.end)
      continue;
    // A token with no letter case reads the same in any case.
    const auto text = cst.text(at);
    if (!cursiv::detail::has_cased_letter(text)) continue;
    const ElementFacts* const facts = g.element(node.element());
    const auto fold = facts != nullptr ? facts->fold : std::uint16_t{0};
    if (!fold) return false;
    if (fold > 1) {
      // A set's one word with no text reads any token by its guard.
      const std::span<const FoldedWord> set = g.foldedSets[fold - 2];
      const auto words = set.front().text.empty()
                             ? set
                             : std::span(std::ranges::equal_range(
                                   set, GrammarWord::key(text), {},
                                   [](const FoldedWord& word) {
                                     return GrammarWord::key(word.text);
                                   }));
      if (std::ranges::none_of(words, [&](const FoldedWord& word) {
            if (!word.text.empty() && !foldedEqual(word.text, text))
              return false;
            if (word.guard == FoldedWord::kPlain) return true;
            if (word.guard == FoldedWord::kNever) return false;
            const auto end = cst.text().data() + node.end;
            if (word.guard == FoldedWord::kWord)
              return !g.lexer->word_width(
                  end, cst.text().data() + cst.text().size());
            if (!_reading)
              _reading = std::make_unique<Reading>(*g.lexer, cst.text(), stop);
            auto& m = _reading->machine;
            if (word.guard & FoldedWord::kMatcher)
              return m.match(word.guard ^ FoldedWord::kMatcher,
                             m.src + node.begin, end) == end;
            return m.settles(word.guard, end);
          }))
        return false;
    }
    read = true;
  }
  return read;
}

bool AstBuilder::joined(NodeId id, std::string_view& out, bool forConverter) {
  const CstNode& top = cst[id];
  // Tokens that touch are one stretch of the source: the stretches are
  // gathered in one reading, and one alone is given as it stands.
  const std::string_view text = cst.text();
  _parts.clear();
  TextOffset begin = 0;
  TextOffset end = 0;
  const CstNode* const first = &top - (top.subtreeSize - 1);
  for (const CstNode* node = first; node <= &top; ++node) {
    if (((node - first) & 0xFFFF) == 0xFFFF) throwIfCancelled(stop);
    if (node->element() >= kSkippedElement || node->subtreeSize != 1) continue;
    if (forConverter && !node->hasMatchedText()) return false;
    if (node->begin == node->end) {
      if (repaired && node->isRecovered()) return false;
      continue;
    }
    if (node->begin != end) {
      if (end != begin) _parts.push_back(text.substr(begin, end - begin));
      begin = node->begin;
    }
    end = node->end;
  }
  const std::string_view last = text.substr(begin, end - begin);
  if (_parts.empty()) {
    out = end != begin ? last : std::string_view{};
  } else {
    _parts.push_back(last);
    out = this->out.keepText(_parts);
  }
  return true;
}

void AstBuilder::fail(std::string message, NodeId at) {
  ParseDiagnostic d;
  d.kind = DiagnosticKind::ConversionError;
  d.message = std::move(message);
  if (at != kNoNode) {
    d.begin = cst[at].begin;
    d.end = cst[at].end;
  }
  out.report(std::move(d));
}

bool AstBuilder::invented(NodeId id) {
  for (; _unchecked <= id; ++_unchecked) {
    if ((_unchecked & (kStopRecords - 1)) == kStopRecords - 1)
      throwIfCancelled(stop);
    const CstNode& n = cst[_unchecked];
    if (n.isRecovered() && n.begin == n.end && n.subtreeSize == 1 &&
        n.element() != kSkippedElement)
      _invented.push_back(_unchecked);
  }
  const auto first = std::ranges::lower_bound(_invented, cst.subtreeBegin(id));
  return first != _invented.end() && *first <= id;
}

void AstBuilder::run(NodeId first, NodeId root) {
  if (tables.readDirect) return tables.readDirect(*this, first, root);
  read(first, root, std::span(tables.deferred, tables.writeCount),
       std::span(tables.records, tables.recordCount - tables.writeCount),
       pending, pending);
}

AstNode* AstBuilder::adopt(const AstTypeTag* type, Pending* first, NodeId id) {
  AstNode* const owner = claim(first, _top, [type](const AstTypeTag* t) {
    return t->derivesFrom(type);
  });
  if (owner == nullptr) broken(id);
  // The node spans what its rule read.
  const auto element = cst[owner->cstNodeId].element();
  const ElementFacts* const facts =
      tables.grammar ? tables.grammar->element(element) : nullptr;
  const bool filled = facts && facts->fills != facts->end;
  out.moveNode(*owner, id, filled);
  return owner;
}

AstNode* AstBuilder::wrapped(Pending* first, Pending* end, NodeId id) {
  AstNode* const inner =
      claim(first, end, [](const AstTypeTag*) { return true; });
  if (inner == nullptr) broken(id);
  for (const Pending* item = first; item != end; ++item)
    if (item->action != kNoAction)
      tables.writes[item->action](*this, inner, *item);
  return inner;
}

AstNode* AstBuilder::take(bool (*takes)(const AstTypeTag*) noexcept, NodeId id,
                          const CstNode& node) {
  return claim(inside(id, node), _top, takes);
}

}  // namespace cursiv::engine
