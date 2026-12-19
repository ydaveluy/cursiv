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
  if (g.indentOpen != nullptr)
    indentOpen = node(*g.indentOpen, caseInsensitive);
  if (g.indentBlock != nullptr)
    indentBlock = node(*g.indentBlock, caseInsensitive);
  if (g.indentClose != nullptr)
    indentClose = node(*g.indentClose, caseInsensitive);
  if (g.indentNewline != nullptr) indentNewline = rule(*g.indentNewline);
  if (g.indentNewlineIn != nullptr)
    indentNewlineIn = node(*g.indentNewlineIn, caseInsensitive);
}

ImageId GrammarImage::node(const ImageDesc& desc, bool folded) {
  auto& known = folded ? _foldedNodes : _nodes;
  const auto parts = [](const ImageDesc* d) {
    return std::span(d->children, d->count);
  };
  return postorder(
      &desc, known, parts, [&](const ImageDesc* current, auto operands) {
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
        if (d.kind == ImageKind::lit && (d.flags & kLitKeyword) &&
            (d.flags & kLitGuardExpr)) {
          const ImageNode& guard = nodes[known.at(operands.front())];
          if (bound == nodes[children[guard.first]].characterClass()) {
            n.flags = (n.flags & ~kLitGuardExpr) | kLitGuardWord;
            n.count = 0;
          }
        }
        for (std::uint32_t i = 0; i < n.count; ++i)
          children.push_back(known.at(operands[i]));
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
  // Only terminal calls can form a cycle. Leave a repeated call for the
  // compiler.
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
  for (ImageId at = id; at != end && _bare[at] == kNoImage; at = next(at))
    _bare[at] = end;
  return end;
}

std::uint32_t GrammarImage::reading_part(const ImageNode& seq) {
  std::uint32_t at = seq.count;
  for (std::uint32_t i = 0; i < seq.count; ++i) {
    const ImageKind kind = nodes[bare(children[seq.first + i])].kind;
    if (kind == ImageKind::notOf || kind == ImageKind::andOf ||
        kind == ImageKind::eof)
      continue;
    if (at != seq.count) return seq.count;
    at = i;
  }
  return at;
}

std::array<ImageId, 3> GrammarImage::paths(ImageId body) {
  // The nodes a path reads through from `body`, numbered as met, with their
  // edges in rows: a choice leads to its arms and a sequence to the part it
  // reads. Reading a terminal a node calls may grow the image.
  std::vector<ImageId> found{bare(body)};
  std::unordered_map<ImageId, std::uint32_t> number{{found.front(), 0}};
  std::vector<std::uint32_t> starts, edges, readAt;
  // Each node's reachable sides, seeded at the leaves.
  std::vector<std::uint8_t> sides;
  std::uint8_t all = 0;
  for (std::uint32_t v = 0; v < found.size(); ++v) {
    starts.push_back(static_cast<std::uint32_t>(edges.size()));
    const ImageNode n = nodes[found[v]];
    const std::uint32_t read =
        n.kind == ImageKind::seq ? reading_part(n) : n.count;
    const auto lead = [&](ImageId child) {
      const auto [it, fresh] = number.try_emplace(
          bare(child), static_cast<std::uint32_t>(found.size()));
      if (fresh) found.push_back(it->first);
      edges.push_back(it->second);
    };
    if (n.kind == ImageKind::choice)
      for (std::uint32_t i = 0; i < n.count; ++i) lead(children[n.first + i]);
    else if (n.kind == ImageKind::seq && read != n.count)
      lead(children[n.first + read]);
    readAt.push_back(read);
    sides.push_back(starts.back() != edges.size() || n.kind == ImageKind::choice
                        ? 0
                    : n.kind != ImageKind::lit     ? 4
                    : (n.flags & kLitKeyword) != 0 ? 1
                                                   : 2);
    all |= sides.back();
  }
  const std::size_t count = found.size();
  starts.push_back(static_cast<std::uint32_t>(edges.size()));
  const auto mixed = [&](std::uint32_t v) {
    return std::popcount(sides[v]) > 1;
  };
  // A body whose paths go to one side or none is that side's node.
  if (std::popcount(all) <= 1) {
    std::array<ImageId, 3> whole{kNoImage, kNoImage, kNoImage};
    if (all != 0) whole[std::countr_zero(all)] = found[0];
    return whole;
  }
  // Split mixed components after their children. Number a cycle before writing
  // its nodes so each arm can name its target.
  std::vector<std::array<ImageId, 3>> on(count, {kNoImage, kNoImage, kNoImage});
  std::vector<ImageId> parts;
  strong_components(starts, edges, [&](std::span<const std::uint32_t> members) {
    std::uint8_t joined = 0;
    for (const auto v : members) {
      joined |= sides[v];
      for (auto e = starts[v]; e < starts[v + 1]; ++e)
        joined |= sides[edges[e]];
    }
    for (const auto v : members) sides[v] = joined;
    const auto first = members.front();
    if (!mixed(first)) return;
    const auto targets = std::span(edges).subspan(
        starts[first], starts[first + 1] - starts[first]);
    const bool cyclic = members.size() > 1 ||
                        std::ranges::find(targets, first) != targets.end();
    for (std::uint8_t k = 0; k < 3; ++k) {
      const auto bit = 1u << k;
      if (!(joined & bit)) continue;
      if (cyclic) {
        if (_cycles.contains({found[first], k})) {
          for (const auto v : members) on[v][k] = _cycles.at({found[v], k});
          continue;
        }
        auto next = static_cast<ImageId>(nodes.size());
        for (const auto v : members) {
          on[v][k] = next++;
          _cycles.emplace(std::pair(found[v], k), on[v][k]);
        }
      }
      for (const auto v : members) {
        const ImageNode n = nodes[found[v]];
        parts.clear();
        for (auto e = starts[v]; e < starts[v + 1]; ++e) {
          const auto w = edges[e];
          if (!(sides[w] & bit)) continue;
          const auto at =
              n.kind == ImageKind::choice ? e - starts[v] : readAt[v];
          parts.push_back(mixed(w) ? on[w][k] : children[n.first + at]);
        }
        if (n.kind == ImageKind::seq) {
          const auto child = parts.front();
          parts.assign(children.begin() + n.first,
                       children.begin() + n.first + n.count);
          parts[readAt[v]] = child;
        }
        if (!cyclic && n.kind == ImageKind::choice && parts.size() == 1) {
          on[v][k] = parts.front();
        } else {
          on[v][k] = group(n.kind, parts);
          if (cyclic) nodes[on[v][k]].flags = kSideCycle;
        }
      }
    }
  });
  return on[0];
}

bool GrammarImage::folds(std::uint32_t rule) const {
  const ImageRuleDesc* ownerGrammar = rules[rule]->ownerGrammar;
  return ownerGrammar != nullptr ? ownerGrammar->caseInsensitive
                                 : caseInsensitive;
}

}  // namespace cursiv::engine::gen
