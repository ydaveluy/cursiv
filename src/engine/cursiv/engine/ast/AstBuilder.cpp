#include "cursiv/engine/ast/AstBuilder.hpp"

#include <algorithm>
#include <functional>
#include <ranges>
#include <utility>

#include "cursiv/engine/parser/Language.hpp"
#include "cursiv/syntax-tree/ParseDiagnostic.hpp"
#include "cursiv/utils/CaseFold.hpp"

namespace cursiv::engine {

namespace {

// Thrown at the record that shows a tape these tables did not write.
struct BrokenTape {
  NodeId id;
};

// Take the first unclaimed node of a fitting class or reject the record.
AstNode* claim(auto items, NodeId id, auto fits) {
  for (auto& item : items)
    if (item.action == kNoAction && item.node && fits(item.node->type))
      return std::exchange(item.node, nullptr);
  throw BrokenTape{id};
}

}  // namespace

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

Pending* AstBuilder::grow() {
  const auto depth = static_cast<std::size_t>(_limit - _base);
  const auto capacity = 2 * depth;
  auto* const wider = new Pending[capacity];
  std::copy_n(_base, depth, wider);
  if (_base != _small) delete[] _base;
  _base = wider;
  _limit = wider + capacity;
  return wider + depth;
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
      if (result.diagnostics.empty()) {
        ParseDiagnostic nothing;
        nothing.kind = DiagnosticKind::ConversionError;
        nothing.message = "the entry rule matched nothing to build from";
        self.out.report(std::move(nothing));
      }
      self.out.finish(nullptr);
      return result;
    }
    const NodeId root = cst.entryRoot();
    AstNode* value = nullptr;
    try {
      const NodeId first = cst.subtreeBegin(root);
      // An extent that reaches past the tape's start wraps above the root.
      if (first > root) [[unlikely]]
        self.broken(root);
      // Tokens and trivia occupy records without producing nodes.
      self.out.reserve((root - first) / 2 + 1);
      Pending* const top = self.run(first, root);
      // The entry owns the last unclaimed node.
      value = claim(std::span(self._base + 1, top) | std::views::reverse, root,
                    [](const AstTypeTag*) { return true; });
    } catch (const BrokenTape& tape) {
      self.fail("the AST could not be materialised from this node", tape.id);
    }
    self.out.finish(value);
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
    poll(steps);
    Gathering& at = _gathering.back();
    if (at.left == 0) {
      // Its parts are whole, the later first.
      std::reverse(_parts.begin() + static_cast<std::ptrdiff_t>(at.base),
                   _parts.end());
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
  bool read = false;
  for (NodeId at = cst.subtreeBegin(id); at <= id; ++at) {
    poll(at);
    const CstNode& node = cst[at];
    if (node.subtreeSize != 1 || node.element() >= kSkippedElement ||
        node.begin == node.end)
      continue;
    // A token with no letter case reads the same in any case.
    const auto text = cst.text(at);
    if (!cursiv::detail::has_cased_letter(text)) continue;
    const ElementFacts* const facts = tables.grammar->element(node.element());
    if (facts == nullptr || !facts->folds) return false;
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
    poll(static_cast<NodeCount>(node - first));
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
  d.begin = cst[at].begin;
  d.end = cst[at].end;
  out.report(std::move(d));
}

bool AstBuilder::invented(NodeId id) {
  for (; _unchecked <= id; ++_unchecked) {
    poll(_unchecked);
    const CstNode& n = cst[_unchecked];
    if (n.isRecovered() && n.begin == n.end && n.subtreeSize == 1 &&
        n.element() != kSkippedElement)
      _invented.push_back(_unchecked);
  }
  const auto first = std::ranges::lower_bound(_invented, cst.subtreeBegin(id));
  return first != _invented.end() && *first <= id;
}

Pending* AstBuilder::run(NodeId first, NodeId root) {
  const CstNode* node = &cst[first];
  const auto writes = tables.writeCount, acts = tables.recordCount;
  const DeferredWrite* const deferred = tables.deferred;
  const AstRecord* const records = tables.records;
  Pending* top = _base + 1;
  for (NodeId id = first; id <= root; throwIfCancelled(stop)) {
    const auto end = id + std::min(root - id, kStopRecords - 1);
    for (; id <= end; ++node, ++id) {
      const auto element = node->element();
      if (element >= acts) continue;
      if (element < writes) {
        const auto [action, member] = deferred[element];
        top = push(top, {id, action, member, nullptr});
      } else {
        const AstRecord& record = records[element - writes];
        top = record.run(*this, id, *node, top, record.write);
      }
    }
  }
  return top;
}

AstNode* AstBuilder::adopt(const AstTypeTag* type, Pending* first, Pending* top,
                           NodeId id) {
  AstNode* const owner =
      claim(std::span(first, top), id,
            [type](const AstTypeTag* t) { return t->derivesFrom(type); });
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
      claim(std::span(first, end), id, [](const AstTypeTag*) { return true; });
  for (const Pending* item = first; item != end; ++item) {
    if (item->action != kNoAction) tables.write(*this, inner, *item, end);
    poll(static_cast<NodeCount>(item - first));
  }
  return inner;
}

AstNode* AstBuilder::take(bool (*takes)(const AstTypeTag*) noexcept, NodeId id,
                          const CstNode& node, Pending* top) {
  return claim(std::span(inside(id, node, top), top), id, takes);
}

}  // namespace cursiv::engine
