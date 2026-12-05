#include "cursiv/engine/grammar/GrammarImage.hpp"

#include "cursiv/engine/grammar/Worklist.hpp"
#include "cursiv/utils/CaseFold.hpp"

namespace cursiv::engine::gen {

void GrammarImage::open(const ImageGrammarDesc& g) {
  // The entry is the first rule read: the rules are numbered from it.
  rule(*g.entry);
  name = g.name;
  trivia = g.trivia;
  bound = g.bound;
  plain = g.plain;
  caseInsensitive = g.caseInsensitive;
  if (g.indentOpen != nullptr) indentOpen = node(*g.indentOpen, caseInsensitive);
  if (g.indentBlock != nullptr) indentBlock = node(*g.indentBlock, caseInsensitive);
  if (g.indentClose != nullptr) indentClose = node(*g.indentClose, caseInsensitive);
  if (g.indentNewline != nullptr) indentNewline = rule(*g.indentNewline);
  if (g.indentNewlineIn != nullptr) indentNewlineIn = node(*g.indentNewlineIn, caseInsensitive);
}

ImageId GrammarImage::node(const ImageDesc& desc, bool folded) {
  auto& known = folded ? _foldedNodes : _nodes;
  const auto parts = [](const ImageDesc* d) { return std::span(d->children, d->count); };
  return postorder(&desc, known, parts, [&](const ImageDesc* current, auto operands) {
    const auto& d = *current;
    const bool folds = folded && d.kind == ImageKind::lit &&
                       detail::has_cased_letter(d.text);
    ImageNode n{.kind = d.kind,
                .flags = static_cast<std::uint8_t>(
                    d.flags | (folds ? kLitFolded : 0)),
                .first = static_cast<ImageId>(children.size()),
                .count = d.count,
                .m = d.m,
                .n = d.n,
                .text = d.text,
                .text2 = d.text2,
                .row = d.row};
    if (d.kind == ImageKind::skip)
      n.trivia = d.trivia;
    else if (d.rule != nullptr)
      n.a = rule(*d.rule);
    if (d.kind == ImageKind::lit && (d.flags & kLitKeyword) && (d.flags & kLitGuardExpr)) {
      const ImageNode& guard = nodes[known.at(operands.front())];
      if (bound == nodes[children[guard.first]].characterClass()) {
        n.flags = (n.flags & ~kLitGuardExpr) | kLitGuardWord;
        n.count = 0;
      }
    }
    for (std::uint32_t i = 0; i < n.count; ++i) children.push_back(known.at(operands[i]));
    nodes.push_back(n);
    return static_cast<ImageId>(nodes.size() - 1);
  });
}

ImageId GrammarImage::group(ImageKind kind, std::span<const ImageId> parts) {
  ImageNode n{};
  n.kind = kind;
  n.first = static_cast<ImageId>(children.size());
  n.count = static_cast<std::uint32_t>(parts.size());
  children.insert(children.end(), parts.begin(), parts.end());
  nodes.push_back(n);
  return static_cast<ImageId>(nodes.size() - 1);
}

std::uint32_t GrammarImage::rule(const ImageRuleDesc& d) {
  if (const auto it = _rules.find(&d); it != _rules.end()) return it->second;
  const auto id = static_cast<std::uint32_t>(rules.size());
  rules.push_back(&d);
  _rules.emplace(&d, id);
  return id;
}

ImageId GrammarImage::bare(ImageId id) {
  const auto next = [&](ImageId at) {
    const ImageNode& n = nodes[at];
    if (n.kind == ImageKind::doc) return children[n.first];
    if (n.kind == ImageKind::ref && stage(n.a).kind == ImageRuleKind::terminal)
      return node(*stage(n.a).body, folds(n.a));
    return at;
  };
  // Only terminal calls can form a cycle. Leave a repeated call for the compiler.
  ImageId end = id;
  for (std::size_t calls = 0;;) {
    if (end < _bare.size() && _bare[end] != kNoImage) {
      end = _bare[end];
      break;
    }
    if (nodes[end].kind == ImageKind::ref && ++calls > rules.size()) break;
    const ImageId to = next(end);
    if (to == end) break;
    end = to;
  }
  _bare.resize(nodes.size(), kNoImage);
  for (ImageId at = id; at != end && _bare[at] == kNoImage; at = next(at)) _bare[at] = end;
  return end;
}

bool GrammarImage::folds(std::uint32_t rule) const {
  const ImageRuleDesc* ownerGrammar = rules[rule]->ownerGrammar;
  return ownerGrammar != nullptr ? ownerGrammar->caseInsensitive
                                 : caseInsensitive;
}

}  // namespace cursiv::engine::gen
