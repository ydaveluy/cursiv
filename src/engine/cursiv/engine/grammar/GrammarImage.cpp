#include "cursiv/engine/grammar/GrammarImage.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <span>
#include <unordered_map>
#include <vector>

#include "cursiv/engine/grammar/StrongComponents.hpp"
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

std::uint32_t GrammarImage::reading_part(const ImageNode& seq) {
  std::uint32_t at = seq.count;
  for (std::uint32_t i = 0; i < seq.count; ++i) {
    const ImageKind kind = nodes[bare(children[seq.first + i])].kind;
    if (kind == ImageKind::notOf || kind == ImageKind::andOf || kind == ImageKind::eof) continue;
    if (at != seq.count) return seq.count;
    at = i;
  }
  return at;
}

std::array<ImageId, 3> GrammarImage::paths(ImageId body) {
  // The nodes a path reads through from `body`, numbered as met, with their
  // edges in rows: a choice leads to its arms and a sequence to the part it
  // reads. Reading a terminal a node calls may grow the image.
  constexpr std::uint8_t kNoPath = 3, kInner = 4;
  std::vector<ImageId> found{bare(body)};
  std::unordered_map<ImageId, std::uint32_t> number{{found.front(), 0}};
  std::vector<std::uint32_t> starts, edges, readAt;
  // Per node with no edge, the side of its paths, or kNoPath.
  std::vector<std::uint8_t> leaf;
  for (std::uint32_t v = 0; v < found.size(); ++v) {
    starts.push_back(static_cast<std::uint32_t>(edges.size()));
    const ImageNode n = nodes[found[v]];
    const std::uint32_t read = n.kind == ImageKind::seq ? reading_part(n) : n.count;
    const auto lead = [&](ImageId child) {
      const auto [it, fresh] = number.try_emplace(bare(child), static_cast<std::uint32_t>(found.size()));
      if (fresh) found.push_back(it->first);
      edges.push_back(it->second);
    };
    if (n.kind == ImageKind::choice)
      for (std::uint32_t i = 0; i < n.count; ++i) lead(children[n.first + i]);
    else if (n.kind == ImageKind::seq && read != n.count)
      lead(children[n.first + read]);
    readAt.push_back(read);
    leaf.push_back(starts.back() != edges.size()  ? kInner
                   : n.kind == ImageKind::choice   ? kNoPath
                   : n.kind != ImageKind::lit      ? 2
                   : (n.flags & kLitKeyword) != 0 ? 0
                                                   : 1);
  }
  const std::size_t count = found.size();
  starts.push_back(static_cast<std::uint32_t>(edges.size()));
  std::vector<std::uint32_t> back(count + 1), from(edges.size());
  for (const std::uint32_t w : edges) ++back[w + 1];
  for (std::size_t v = 0; v < count; ++v) back[v + 1] += back[v];
  std::vector<std::uint32_t> at(back.begin(), back.end() - 1);
  for (std::uint32_t v = 0; v < count; ++v)
    for (std::uint32_t e = starts[v]; e < starts[v + 1]; ++e) from[at[edges[e]]++] = v;
  // Per node, the sides its paths go to.
  std::vector<std::uint8_t> sides(count);
  std::vector<std::uint32_t> work;
  for (std::uint8_t k = 0; k < 3; ++k) {
    const auto bit = static_cast<std::uint8_t>(1u << k);
    for (std::uint32_t v = 0; v < count; ++v)
      if (leaf[v] == k) {
        sides[v] |= bit;
        work.push_back(v);
      }
    while (!work.empty()) {
      const std::uint32_t w = work.back();
      work.pop_back();
      for (std::uint32_t i = back[w]; i < back[w + 1]; ++i)
        if ((sides[from[i]] & bit) == 0) {
          sides[from[i]] |= bit;
          work.push_back(from[i]);
        }
    }
  }
  const auto mixed = [&](std::uint32_t v) { return std::popcount(sides[v]) > 1; };
  // A body whose paths go to one side or none is that side's node.
  if (!mixed(0)) {
    std::array<ImageId, 3> whole{kNoImage, kNoImage, kNoImage};
    if (sides[0] != 0) whole[std::countr_zero(sides[0])] = found[0];
    return whole;
  }
  // The components, each after those it leads to, and whether one goes round.
  std::vector<std::uint32_t> order, begins;
  std::vector<bool> round;
  strong_components(starts, edges, [&](std::span<const std::uint32_t> members) {
    const std::uint32_t v = members.front();
    begins.push_back(static_cast<std::uint32_t>(order.size()));
    round.push_back(members.size() > 1 ||
                    std::ranges::find(edges.begin() + starts[v], edges.begin() + starts[v + 1], v) !=
                        edges.begin() + starts[v + 1]);
    order.insert(order.end(), members.begin(), members.end());
  });
  begins.push_back(static_cast<std::uint32_t>(count));
  // The nodes whose paths go to several sides that the sides of `body` are made of.
  std::vector<bool> used(count);
  used[0] = true;
  work.push_back(0);
  while (!work.empty()) {
    const std::uint32_t v = work.back();
    work.pop_back();
    for (std::uint32_t e = starts[v]; e < starts[v + 1]; ++e)
      if (const std::uint32_t w = edges[e]; !used[w] && mixed(w)) {
        used[w] = true;
        work.push_back(w);
      }
  }
  // Per side, per such node, the node of its paths on that side, made of its
  // parts' after them: a part whose paths are all on the side is the child as
  // written. The nodes of a component that goes round are made first, then
  // filled, and marked as a cycle, once for all bodies; elsewhere a choice
  // with one part is that part.
  std::array<std::vector<ImageId>, 3> on;
  std::vector<ImageId> parts;
  for (std::uint8_t k = 0; k < 3; ++k) {
    const auto bit = static_cast<std::uint8_t>(1u << k);
    on[k].assign(count, kNoImage);
    const auto parts_of = [&](std::uint32_t v) {
      const ImageNode n = nodes[found[v]];
      parts.clear();
      for (std::uint32_t e = starts[v]; e < starts[v + 1]; ++e) {
        const std::uint32_t w = edges[e];
        const ImageId child = children[n.first + (n.kind == ImageKind::choice ? e - starts[v] : readAt[v])];
        if ((sides[w] & bit) != 0) parts.push_back(mixed(w) ? on[k][w] : child);
      }
      if (n.kind == ImageKind::seq) {
        const ImageId part = parts.front();
        parts.assign(children.begin() + n.first, children.begin() + n.first + n.count);
        parts[readAt[v]] = part;
      }
      return n;
    };
    for (std::size_t c = 0; c + 1 < begins.size(); ++c) {
      const auto members = std::span(order).subspan(begins[c], begins[c + 1] - begins[c]);
      const std::uint32_t first = members.front();
      if (!used[first] || (sides[first] & bit) == 0) continue;
      if (round[c]) {
        if (_cycles.contains({found[first], k})) {
          for (const std::uint32_t v : members) on[k][v] = _cycles.at({found[v], k});
          continue;
        }
        for (const std::uint32_t v : members) {
          ImageNode made{};
          made.kind = parts_of(v).kind;
          made.flags = kSideCycle;
          made.first = static_cast<ImageId>(children.size());
          made.count = static_cast<std::uint32_t>(parts.size());
          on[k][v] = static_cast<ImageId>(nodes.size());
          _cycles.emplace(std::pair(found[v], k), on[k][v]);
          nodes.push_back(made);
          children.resize(children.size() + parts.size());
        }
        for (const std::uint32_t v : members) {
          parts_of(v);
          std::ranges::copy(parts, children.begin() + nodes[on[k][v]].first);
        }
        continue;
      }
      const ImageNode n = parts_of(first);
      on[k][first] = parts.size() == 1 && n.kind == ImageKind::choice ? parts.front() : group(n.kind, parts);
    }
  }
  return {on[0][0], on[1][0], on[2][0]};
}

bool GrammarImage::folds(std::uint32_t rule) const {
  const ImageRuleDesc* ownerGrammar = rules[rule]->ownerGrammar;
  return ownerGrammar != nullptr ? ownerGrammar->caseInsensitive
                                 : caseInsensitive;
}

}  // namespace cursiv::engine::gen
