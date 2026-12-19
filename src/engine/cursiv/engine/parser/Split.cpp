#include "cursiv/engine/parser/Split.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <iterator>
#include <map>
#include <optional>
#include <ranges>
#include <set>
#include <span>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

#include "cursiv/engine/parser/Routes.hpp"

namespace cursiv::engine {

namespace {

// A reading at a token boundary and its choices since the search began.
struct Ahead : Reading {
  std::uint32_t arm = kNoStack, path = kNoStack;
  TextOffset invented = 0;
  bool done = false, stepped = false;

  struct Trace {
    std::uint32_t node, arm, path;
  };
  Trace trace() const { return {node, arm, path}; }
};

}  // namespace

bool Explorer::visited(std::uint32_t production, const char* p,
                       Token held) const {
  const auto closure = options.closure;
  return !closure->seen
              .insert({node, fresh, production,
                       closure->guards ? *closure->guards : 0,
                       static_cast<TextOffset>(p - text.src),
                       held.end ? static_cast<TextOffset>(held.end - text.src)
                                : kNoStack,
                       held.head, closure->context, indented})
              .second;
}

namespace {

std::uint64_t join_hash(std::uint32_t state, std::uint32_t parent,
                        TextOffset end, std::uint64_t held,
                        TextOffset heldEnd) {
  std::uint64_t key =
      (std::uint64_t{parent} << 32 | state) * 0x9E3779B97F4A7C15ull;
  key ^= held ^ (std::uint64_t{end} << 32 | heldEnd);
  return std::rotl(key * 0xC2B2AE3D27D4EB4Full, 32);
}

std::uint64_t path_key(std::uint32_t group, std::uint32_t start,
                       std::span<const std::uint32_t> path) {
  std::uint32_t hash = (group ^ start) * 16777619u;
  for (auto child : path) hash = (hash ^ child) * 16777619u;
  return (std::uint64_t{group} << 32) | hash;
}

}  // namespace

std::uint32_t Cactus::place_of(const Node& n) {
  auto key = n.held + std::bit_cast<std::uint64_t>(n.indent) + n.state +
             (std::uint64_t{n.second} << 16) + n.heldEnd + (n.tag >> kTagBits);
  if ((n.tag & (kPlain | kWith)) != 0) key ^= n.parent * 0x85EBCA6Bu;
  return static_cast<std::uint32_t>((key * 0x9E3779B97F4A7C15ull) >> 32);
}

CURSIV_ALWAYS_INLINE inline std::uint32_t& Cactus::slot_for(const Node& n,
                                                            auto matches) {
  const bool plain = (n.tag & kPlain) != 0, with = (n.tag & kWith) != 0;
  auto& index = plain ? _plain : _front;
  auto& slots = index.slots;
  const auto base = index.base;
  const auto mask = slots.size() - 1;
  // On collision the full hash gives an odd stride through the power-of-two
  // table.
  const auto group = with ? n.last : n.state;
  const auto key = plain || with ? n.parent * 0x85EBCA6Bu
                                 : static_cast<std::uint32_t>(n.held);
  auto slot = (group + key) & mask;
  const auto collision = [&] {
    return slots[slot] >= base && !matches(slots[slot] - base);
  };
  if (collision()) [[unlikely]] {
    const auto step = place_of(n) | 1u;
    do {
      slot = (slot + step) & mask;
    } while (collision());
  }
  return slots[slot];
}

void Cactus::grow(Index& index, std::size_t extra) {
  const auto size =
      std::bit_ceil(index.slots.size() + 2 * (extra - index.room));
  std::vector<std::uint32_t> old(size);
  old.swap(index.slots);
  index.room += static_cast<std::uint32_t>((size - old.size()) / 2);
  for (const auto saved : old)
    if (saved >= index.base)
      slot_for(_nodes[saved - index.base], [](auto) { return false; }) = saved;
}

void Cactus::wait(std::uint32_t node) {
  if (node < _base) return;
  const auto slot_of = [&](std::uint32_t at) -> std::uint32_t& {
    const Node& n = _nodes[at - _base];
    return slot_for(n, [&](auto index) { return index == at - _base; });
  };
  // Reserve the prefix up to the first indexed member. A head reaches its
  // second member directly, even when that member has no slot.
  auto end = node;
  std::uint32_t extra = 0;
  while (end != kNoStack && slot_of(end) < _front.base) {
    ++extra;
    end = next(end);
  }
  if (extra > _front.room) grow(_front, extra);
  for (auto at = node; at != end; at = next(at))
    slot_of(at) = _front.base + (at - _base);
  _front.room -= extra;
}

std::uint32_t Cactus::intern_node(std::uint32_t state, std::uint32_t parent,
                                  std::uint32_t depth, std::uint64_t held) {
  const auto count = static_cast<std::uint32_t>(_nodes.size());
  const Node sought{state, depth, held, kNoHeldEnd, parent, kPlain};
  const auto same = [&](const Node& n) {
    return (n.tag & kPlain) != 0 && n.state == state && n.parent == parent &&
           n.second == depth && n.held == held;
  };
  // A parent's first child is often made right after it; the last node has
  // none.
  const std::uint32_t child = parent + 1 - _base;
  if (child < count && same(_nodes[child])) return parent + 1;
  auto* slot = &slot_for(
      sought, [&](auto at) { return child != count && same(_nodes[at]); });
  if (*slot >= _plain.base) return _base + (*slot - _plain.base);
  if (_plain.room == 0) [[unlikely]] {
    grow(_plain);
    slot = &slot_for(sought, [](auto) { return false; });
  }
  _nodes.push_back(sought);
  *slot = _plain.base + count;
  --_plain.room;
  return _base + count;
}

Cactus::Pushed Cactus::push(std::uint32_t state, std::uint32_t parent,
                            Place place, std::uint64_t heldHead,
                            TextOffset heldEnd, Derivation made,
                            std::size_t childCount, std::uint32_t group) {
  const auto tag = place.invented << kTagBits;
  Node sought{state, place.end, heldHead, heldEnd,  parent,
              tag,   0,         kNoStack, kNoStack, place.indent};
  // The head links directly to the second member. Later members need their own
  // slots.
  const auto append = [&](std::uint32_t first, std::uint32_t* entry) -> Pushed {
    const auto count = static_cast<std::uint32_t>(_nodes.size());
    const auto node = _base + count;
    _nodes.emplace_back(state, place.end, heldHead, heldEnd, parent, sought.tag,
                        0u, kNoStack, sought.last, place.indent, made);
    if (entry && _front.room == 0) [[unlikely]] {
      try {
        grow(_front);
      } catch (...) {
        _nodes.pop_back();
        throw;
      }
      entry = &slot_for(_nodes.back(), [](auto) { return false; });
    }
    if (entry) {
      *entry = _front.base + count;
      --_front.room;
      if (first == kNoStack) [[likely]]
        return {node, false};
    }
    Node& head = _nodes[first];
    if ((head.tag & kPassed) != 0 && _late == kNoStack) _late = node;
    if (entry)
      _nodes[head.last - _base].next = node;
    else
      head.next = node;
    head.last = node;
    head.tag |= kStands;
    _joined = true;
    return {node, true};
  };
  if (group == kNoStack) {
    auto* slot = &slot_for(sought, [&](auto at) {
      const Node& n = _nodes[at];
      return n.state == state && n.second == place.end && n.held == heldHead &&
             n.heldEnd == heldEnd && (n.tag & ~(kPassed | kStands)) == tag &&
             std::bit_cast<std::uint64_t>(n.indent) ==
                 std::bit_cast<std::uint64_t>(place.indent);
    });
    if (*slot < _front.base) [[likely]]
      return append(kNoStack, slot);
    group = _base + (*slot - _front.base);
  }
  const auto first = group - _base;
  if (_nodes[first].parent == parent) return add_way(group, made, childCount);
  sought.tag |= kWith;
  sought.last = group;
  const auto second = _nodes[first].next;
  if (second == kNoStack) return append(first, nullptr);
  if (_nodes[second - _base].parent == parent)
    return add_way(second, made, childCount);
  auto* slot = &slot_for(sought, [&](auto at) {
    const Node& n = _nodes[at];
    return (n.tag & kWith) != 0 && n.last == sought.last && n.parent == parent;
  });
  if (*slot >= _front.base)
    return add_way(_base + (*slot - _front.base), made, childCount);
  return append(first, slot);
}

Cactus::Pushed Cactus::add_way(std::uint32_t node, Derivation made,
                               std::size_t count) {
  const Pushed pushed{node, true};
  auto& head = _nodes[node - _base].first;
  const auto children = kids(made, count);
  const auto same = [&](std::uint32_t at) {
    const auto& known = way(node, at);
    return known.production == made.production &&
           std::ranges::equal(children, kids(known, count));
  };
  const auto reuse = [&] {
    _kids.resize(_kids.size() - count);
    return pushed;
  };
  if (same(head)) return reuse();
  const auto id = static_cast<std::uint32_t>(_ways.size()) + 1;
  auto indexed = _alternatives.end();
  if (const auto next = way(node, head).next; next != kNoStack) {
    const auto at = node - _base;
    if (at >= _second.size()) _second.resize(at + 1);
    if (way(node, next).next == kNoStack) _second[at] = head;
    const auto second = _second[at];
    if ((second != head && same(second)) || same(way(node, second).next))
      return reuse();

    const auto key = path_key(second, made.production, children);
    const auto [first, end] = _alternatives.equal_range(key);
    for (auto it = first; it != end; ++it)
      if (same(it->second)) return reuse();
    indexed = _alternatives.emplace(key, id);
  }
  made.next = head;
  try {
    _ways.push_back(made);
  } catch (...) {
    if (indexed != _alternatives.end()) _alternatives.erase(indexed);
    throw;
  }
  head = id;
  return pushed;
}

void Cactus::append_reverse(std::vector<std::uint32_t>& out,
                            std::uint32_t choice, bool pending) const {
  while (choice != kNoStack) {
    const Choice& c = _choices[choice];
    out.push_back(c.arm);
    choice = pending ? c.pending : c.path;
  }
}

void Cactus::noted(std::uint32_t top, std::uint32_t node, std::uint32_t count) {
  if (node - _fresh >= _seenOf.size())
    _seenOf.resize(_nodes.size() + _base - _fresh, 0u);
  auto& last = _seenOf[node - _fresh];
  const auto links = std::span(_kids).last(count);
  const auto path = [&](const Seen& seen) {
    return std::span(_seenLinks).subspan(seen.links, seen.count);
  };
  auto indexed = _walkIndex.end();
  if (last != 0) {
    const auto same = [&](const Seen& seen) {
      return seen.top == top && std::ranges::equal(links, path(seen));
    };
    const Seen& before = _seen[last - 1];
    if (same(before)) return;
    // The latest walk is checked directly. Only its predecessors need the
    // index.
    if (before.next != 0) {
      const auto [first, end] =
          _walkIndex.equal_range(path_key(node, top, links));
      for (auto it = first; it != end; ++it)
        if (same(_seen[it->second])) return;
    }
    indexed =
        _walkIndex.emplace(path_key(node, before.top, path(before)), last - 1);
  }
  const auto start = _seenLinks.size();
  try {
    if (count) _seenLinks.insert(_seenLinks.end(), links.begin(), links.end());
    _seen.push_back({top, static_cast<std::uint32_t>(start), count, last});
  } catch (...) {
    _seenLinks.resize(start);
    if (last != 0) _walkIndex.erase(indexed);
    throw;
  }
  last = static_cast<std::uint32_t>(_seen.size());
}

std::uint32_t Cactus::descend(std::uint32_t top, std::uint32_t node,
                              std::uint32_t count, std::uint32_t done,
                              Routes& routes, bool keep, bool inspect) {
  routes.save(*this);
  if (keep && _kids.capacity() == 0) _kids.reserve(32);
  if (inspect) routes.inspected = true;
  routes.top = top;
  const std::size_t kept = _kids.size();
  auto pin = routes.head;
  // Whether it took each node's own way so far.
  bool own = true;
  for (; count != 0; --count, ++done) {
    if (inspect && node == kNoStack) break;
    std::uint32_t taken = node;
    if (node < _base) {
      --node;
    } else {
      Node& n = _nodes[node - _base];
      if (keep) {
        // A way pinned was noted as it was first taken.
        if (node >= _fresh && node != top && pin == kNoStack)
          noted(top, node, own ? 0 : done);
        n.tag |= kPassed;
      }
      if (pin != kNoStack && routes.pins[pin].first == node) {
        taken = routes.pins[pin].node;
        pin = routes.pins[pin].next;
      } else if ((n.tag & kStands) != 0 && pin == kNoStack) {
        // Share only the last fork reached along the original parents.
        // Earlier alternatives replay from the top of the reduction.
        for (const Member& member : _group)
          routes.forks.push_back(
              routes.pin(member.node, first_of(member.node), kNoStack));
        _group.clear();
        const std::uint32_t rest = count - 1;
        const bool takes =
            keep && !routes.inspected && (!_parts || (routes.share && own));
        for (std::uint32_t at = n.next; at != kNoStack; at = next(at)) {
          std::uint32_t under = _nodes[at - _base].parent;
          bool plain = takes;
          for (std::uint32_t left = rest; plain && left != 0; --left) {
            plain =
                under < _fresh &&
                (under < _base || (_nodes[under - _base].tag & kStands) == 0);
            under = parent(under);
          }
          if (plain && (rest != 0 || state(under) == state(n.parent)))
            _group.push_back({at, under});
          else
            routes.forks.push_back(routes.pin(at, node, routes.tail));
        }
        _groupRest = rest;
        if (inspect) routes.take(node, node);
        _parts = true;
      }
      // Else it came to stand for others after the way was pinned: its own.
      own &= taken == node;
      node = _nodes[taken - _base].parent;
    }
    if (keep) _kids.push_back(taken);
  }
  if (inspect) _kids.resize(kept);
  return node;
}

bool Cactus::forks(std::uint32_t node) {
  if (!branched()) return false;
  for (auto at = node; at != kNoStack && at >= _base; at = parent(at)) {
    const auto& n = _nodes[at - _base];
    if (n.last == kNoStack || (n.tag & kWith) != 0) continue;
    // Parents never change. Only a positive answer survives later joins.
    while (node != at) {
      auto& child = _nodes[node - _base];
      if ((child.tag & kWith) == 0) child.last = node;
      node = child.parent;
    }
    return true;
  }
  return false;
}

[[gnu::flatten]] void Explorer::push(std::uint32_t state,
                                     std::uint32_t production, Token held) {
  if (options.routes && options.keepShift) [[likely]] {
    node = made(state, held, production);
  } else {
    if (options.closure) fresh = left > fresh ? 0 : fresh - left + 1;
    node = options.keepShift ? stacks.intern(state, node)
                             : stacks.probe(state, node);
    if (options.routes && stacks.parts()) {
      options.routes->arm = arm;
      events = kParted;
    }
  }
  ++text.explored;
}

[[gnu::flatten]] Exit Explorer::shifted() {
  ++text.explored;
  if (!options.keepShift) return Exit::shifted;
  if (options.routes == nullptr) {
    node = stacks.intern(resume >> 1, node);
    return Exit::shifted;
  }
  node = made(resume >> 1, taken, kNoProduction);
  if ((events & kMet) == 0) return Exit::shifted;
  if (const auto member = stacks.take_late(); member != kNoStack) [[unlikely]]
    options.routes->replay(stacks, text.src, member);
  return Exit::joined;
}

std::uint32_t Explorer::made(std::uint32_t state, Token held,
                             std::uint32_t production) {
  const TextOffset heldEnd = held.end == nullptr
                                 ? Cactus::kNoHeldEnd
                                 : static_cast<TextOffset>(held.end - text.src);
  const Derivation way{
      .production = production, .kids = stacks.kept() - left, .arm = arm};
  const Cactus::Place place{read(), invented, indented};
  const bool split = stacks.parts();
  if (split) [[unlikely]]
    options.routes->arm = arm;
  const auto pushed =
      split && stacks.grouped()
          ? stacks.push_group(state, node, place, held.head, heldEnd, way, left,
                              *this)
          : stacks.push(state, node, place, held.head, heldEnd, way, left);
  events = (split ? kParted : 0) | (pushed.met ? kMet : 0);
  arm = kNoStack;
  return pushed.node;
}

// Resume dependent walks in their original order, each down the new parent.
void Routes::replay(const Cactus& stacks, const char* src, std::uint32_t node) {
  const auto first = stacks.first_of(node);
  for (; node != kNoStack; node = stacks.next(node)) {
    const auto reread = [&](std::uint32_t from,
                            std::span<const std::uint32_t> taken) {
      std::uint32_t path = kNoStack;
      for (const auto child : taken)
        path = pin(child, stacks.first_of(child), path);
      path = pin(node, first, path);
      const Cactus::Stand stand = stacks.stand(from);
      const Reading start{from, stand.resume(), src + stand.at,
                          stand.token(src), stand.indent};
      entries.push_back({start, kNoStack, stand.invented, {.pin = path}});
    };
    reread(first, {});
    stacks.walks(first, reread);
  }
}

void Routes::branch(const Explorer& x, State<Explorer>* again, const char* p,
                    NodeCount cell, Token tok) {
  // A reduction that made its node took its split action with it.
  const std::uint32_t pending =
      (x.events & Explorer::kParted) != 0 ? arm : x.arm;
  const Reading start{top, x.resume, x.at, tok, x.indented};
  for (const auto path : forks)
    entries.push_back({start, pending, x.invented, {again, p, cell, path}});
  forks.clear();
}

bool Explorer::parted(State<Explorer>* again, const char* p, NodeCount cell,
                      const char* tokenEnd, std::uint64_t tokenHead) {
  Routes& routes = *options.routes;
  if (!routes.forks.empty()) [[unlikely]]
    routes.branch(*this, again, p, cell, {tokenEnd, tokenHead});
  routes.follow(kNoStack);
  const bool met = (std::exchange(events, 0) & kMet) != 0;
  const auto member = stacks.take_late();
  if (member != kNoStack) {
    // Continue at this goto only when no other reading needs the new parent.
    const auto first = stacks.first_of(member);
    if (met && member == node && p == at &&
        routes.propagation != Routes::Propagation::off &&
        stacks.next(member) == kNoStack && !stacks.walks_from(first)) {
      throwIfCancelled(text.stop);
      ++text.explored;
      routes.propagation = Routes::Propagation::followed;
      stacks.pinned(true, member);
      node = first;
      return false;
    }
    routes.replay(stacks, text.src, member);
  }
  stacks.pinned(false);
  return met;
}

namespace {

// A fallback stays active until its last branch leaves the pending stack.
struct Forks {
  void clear() {
    _active.clear();
    _entered.clear();
  }
  bool enter(const Reading& r, std::uint32_t first, std::size_t pending) {
    const auto [site, fresh] = _active.insert(r.site(first));
    if (fresh) _entered.emplace_back(pending, site);
    return fresh;
  }
  bool pending(const Routes& routes) {
    while (!_entered.empty() &&
           _entered.back().first == routes.entries.size()) {
      _active.erase(_entered.back().second);
      _entered.pop_back();
    }
    return !routes.entries.empty();
  }

 private:
  std::set<SplitSite> _active;
  std::vector<std::pair<std::size_t, std::set<SplitSite>::iterator>> _entered;
};

// A derivation and the level reached in its unit chain. An original frame has
// no way.
struct Cursor {
  std::uint32_t node = kNoStack;
  std::uint32_t way = kNoStack;
  std::uint32_t level = 0;
  std::uint32_t list = 0;
  bool unit(const Tables& t) const { return list && level < t.unitWord[list]; }
  Cursor inner() const { return {node, way, level + 1, list}; }
  bool operator==(const Cursor&) const = default;
};

// The order among the ways a node was made. Where they read different
// tokens from one place, the lexer's choice at the first tells; else the
// decisions of two ways are compared as a reading from the top down meets them,
// and the first that differs tells.
class Election {
 public:
  Election(const Machine& text, Cactus& stacks)
      : t(text.t), text(text), stacks(stacks), stop(text.stop) {}

  // Forgets what was elected. The frames end where the readings begin, at
  // `origin`.
  void clear(TextOffset origin) {
    _origin = origin;
    _frozen = 0;
    pruned.clear();
    _need = kNoStack;
    _waiting.clear();
    _open.clear();
    _remaining.clear();
    _x.clear();
    _y.clear();
    _folds.clear();
    if (!_verdicts.empty()) _verdicts = decltype(_verdicts){};
    if (!_apart.empty()) {
      _apart.clear();
      _copied = _forest = 0;
      _scanned.clear();
      if (!_shifts.empty()) _shifts = decltype(_shifts){};
    }
  }

  // The lexer's choice between the readings on `a` and `b`: -1 for `a`, 1 for
  // `b` at the first place their texts since they parted read different
  // tokens; 0 where none tells.
  int lexical(std::uint32_t a, std::uint32_t b) {
    if (_apart.empty()) return 0;
    std::uint32_t x = a, y = b;
    while (x != y) {
      if (x > y)
        x = stacks.parent(x);
      else
        y = stacks.parent(y);
    }
    const auto end = [&](std::uint32_t n) {
      return n >= stacks.base() ? stacks.end(n) : 0;
    };
    const TextOffset last = apart(x, std::max(end(a), end(b)));
    if (last == kNoPlace) return 0;
    for (std::uint32_t n = a; n != x; n = stacks.parent(n)) _x.push_back(n);
    for (std::uint32_t n = b; n != x; n = stacks.parent(n)) _y.push_back(n);
    int lex = tokens(0, 0, last);
    while (_need != kNoStack) {
      elected(_need);
      lex = tokens(0, 0, last);
    }
    _x.clear();
    _y.clear();
    return lex;
  }

  // Tokens at this position differ in length or rank. Elections spanning it
  // compare tokens first. Positions include shifts without text.
  void readApart(TextOffset place) {
    const auto at = std::ranges::lower_bound(_apart, place);
    if (at == _apart.end() || *at != place) _apart.insert(at, place);
  }

  std::vector<std::uint32_t> pruned;

  // Earlier nodes can gain no more ways. A sole path leaves no lexical
  // differences for later elections to compare.
  void freeze(bool sole) {
    _frozen = stacks.size();
    if (!_apart.empty() && sole && !stacks.branched() && !stacks.revision())
      _apart.clear();
  }
  bool sharing(std::uint32_t p) const {
    return _frozen && _apart.empty() && p != kNoProduction &&
           t.productionOrder && (t.productionOrder[p] & 7) == 3;
  }

  // With the same list base, a longer prefix wins both as a complete fold and
  // inside a later turn if its last item also wins on its own.
  bool preferred(std::uint32_t a, std::uint32_t b, std::uint32_t last) {
    if (stacks.end(a) <= stacks.end(b) || last - stacks.base() >= _frozen)
      return false;
    const auto& x = selected(a);
    const auto& y = selected(b);
    if (x.production != y.production || !sharing(x.production) ||
        t.productionSize[x.production] != 2 ||
        kids(x).back() >= stacks.base() || kids(x).back() != kids(y).back() ||
        cursor(a).unit(t) || cursor(b).unit(t) || !before(a, b))
      return false;
    pruned.push_back(b);
    return true;
  }

  // The split actions in reading order. A merged reading takes its choices from
  // the elected ways.
  void plan(const Ahead::Trace& trace, std::vector<std::uint32_t>& out) {
    const auto begin = out.size();
    if (trace.path != kNoStack && stacks.revision() == 0) {
      stacks.append_reverse(out, trace.path, false);
    } else {
      if (!_apart.empty()) _forest = stacks.size() + stacks.revision();
      stacks.append_reverse(out, trace.arm, true);
      for (auto top = trace.node; top != kNoStack && top >= stacks.base();
           top = stacks.parent(top)) {
        std::span<const std::uint32_t> nodes(&top, 1);
        for (;;) {
          while (!nodes.empty()) {
            throwIfCancelled(stop);
            const auto node = nodes.front();
            nodes = nodes.subspan(1);
            if (node < stacks.base()) continue;
            const auto& way = selected(node);
            if (way.arm != kNoStack) stacks.append_reverse(out, way.arm, true);
            const auto children = kids(way);
            if (children.empty()) continue;
            if (!nodes.empty()) _open.push_back(nodes);
            nodes = children;
          }
          if (_open.empty()) break;
          nodes = _open.back();
          _open.pop_back();
        }
      }
    }
    std::reverse(out.begin() + begin, out.end());
  }

  // What `shared` found of one plan. Per node: where its own actions stop
  // matching the plan from `from`, and where those of its stack do from the
  // first, each with whether all of them match. Then the nodes being
  // compared, each with where it began and the children done; the nodes of a
  // stack not compared yet; and the actions of one list of choices.
  struct Compared {
    struct Node {
      std::uint32_t from = 0, to = 0, stack = 0;
      bool known = false, whole = false, stackKnown = false, stackWhole = false;
    };
    struct Open {
      std::uint32_t node, from, kids;
    };
    std::vector<Node> nodes;
    std::vector<Open> open;
    std::vector<std::uint32_t> spine, listed;
  };

  // How many of the first actions of `plan` the reading of `trace` took too,
  // as `plan(trace)` lists them, up to the first that differs or to its last.
  // `found` serves one plan, which may only shorten between two calls.
  [[gnu::cold]] CURSIV_NOINLINE std::size_t shared(
      const Ahead::Trace& trace, std::span<const std::uint32_t> plan,
      Compared& found) {
    if (trace.path != kNoStack && stacks.revision() == 0)
      return along(trace.path, false, 0, plan, found).first;
    std::uint32_t node = trace.node;
    for (; node != kNoStack && node >= stacks.base() &&
           !compared(found, node).stackKnown;
         node = stacks.parent(node))
      found.spine.push_back(node);
    std::uint32_t at = 0;
    bool whole = true;
    if (node != kNoStack && node >= stacks.base()) {
      const Compared::Node& under = compared(found, node);
      at = under.stack;
      whole = under.stackWhole;
    }
    for (; !found.spine.empty(); found.spine.pop_back()) {
      if (whole) {
        const auto [to, all] = matched(found.spine.back(), at, plan, found);
        at = to;
        whole = all;
      }
      Compared::Node& kept = compared(found, found.spine.back());
      kept.stackKnown = true;
      kept.stack = at;
      kept.stackWhole = whole;
    }
    return whole ? along(trace.arm, true, at, plan, found).first : at;
  }

  // Compare the symbols reached over the same parent, in the state above them.
  bool before(std::uint32_t a, std::uint32_t b) {
    if (const int lex = lexical(a, b); lex != 0) return lex < 0;
    auto over = stacks.state(a);
    while (stacks.parent(a) != stacks.parent(b)) {
      over = stacks.state(a);
      a = stacks.parent(a);
      b = stacks.parent(b);
      if (a == kNoStack || b == kNoStack || a < stacks.base() ||
          b < stacks.base() || stacks.state(a) != stacks.state(b))
        return false;
    }
    _remaining.push_back({{a}, {b}, false, over});
    for (;;) {
      const int rank = order(0);
      if (_need == kNoStack) return rank < 0;
      elected(_need);
    }
  }

 private:
  // Way zero has no successor.
  const Derivation& selected(std::uint32_t node) {
    auto best = stacks.ways(node);
    if (best != 0 && stacks.way(node, best).next != kNoStack)
      best = elected(node);
    return stacks.way(node, best);
  }
  [[nodiscard]] Compared::Node& compared(Compared& found,
                                         std::uint32_t node) const {
    const std::size_t at = node - stacks.base();
    if (at >= found.nodes.size()) found.nodes.resize(at + 1);
    return found.nodes[at];
  }
  // Where the actions of `root`, listed as `plan` lists them, stop matching
  // `plan` read from `from`, and whether all of them match. Each node is
  // compared once from one place; past the end of `plan` none is.
  std::pair<std::uint32_t, bool> matched(std::uint32_t root, std::uint32_t from,
                                         std::span<const std::uint32_t> plan,
                                         Compared& found) {
    if (const Compared::Node& known = compared(found, root);
        known.known && known.from == from)
      return {known.to, known.whole};
    // A plan lists each choice of the graph once at most.
    const auto end = static_cast<std::uint32_t>(plan.size());
    std::uint32_t at = from;
    bool whole = true;
    found.open.push_back({root, from, 0});
    while (!found.open.empty()) {
      throwIfCancelled(stop);
      const std::uint32_t node = found.open.back().node;
      const auto& made = selected(node);
      const auto children = kids(made);
      bool opened = false;
      for (auto& done = found.open.back().kids;
           whole && at < end && done < children.size();) {
        const auto kid = children[children.size() - ++done];
        if (kid < stacks.base()) continue;
        if (const auto& known = compared(found, kid);
            known.known && known.from == at) {
          at = known.to;
          whole = known.whole;
          continue;
        }
        found.open.push_back({kid, at, 0});
        opened = true;
        break;
      }
      if (opened) continue;
      if (at >= end) whole = false;
      if (whole) std::tie(at, whole) = along(made.arm, true, at, plan, found);
      Compared::Node& kept = compared(found, node);
      kept.known = true;
      kept.from = found.open.back().from;
      kept.to = at;
      kept.whole = whole;
      found.open.pop_back();
    }
    return {at, whole};
  }

  // Where the choices listed from `choice`, back to its last node when
  // `pending`, stop matching `plan` read from `at` oldest first, and whether
  // all of them match.
  std::pair<std::uint32_t, bool> along(std::uint32_t choice, bool pending,
                                       std::uint32_t at,
                                       std::span<const std::uint32_t> plan,
                                       Compared& found) const {
    if (choice == kNoStack) return {at, true};
    found.listed.clear();
    stacks.append_reverse(found.listed, choice, pending);
    for (const std::uint32_t action : found.listed | std::views::reverse) {
      if (at >= plan.size() || plan[at] != action) return {at, false};
      ++at;
    }
    return {at, true};
  }

  // The way of `root` the grammar prefers, the only one the node keeps. The
  // nodes its order waits for are elected first.
  std::uint32_t elected(std::uint32_t root) {
    _need = root;
    do {
      throwIfCancelled(stop);
      if (_need != kNoStack) {
        const auto node = std::exchange(_need, kNoStack);
        const auto best = stacks.ways(node);
        _waiting.emplace_back(node, best, stacks.way(node, best).next,
                              _remaining.size(), _x.size(), _y.size());
      }
      auto& [node, best, other, base, x, y] = _waiting.back();
      if (other == kNoStack) {
        if (!_scanned.empty()) scan(node, best);
        if (_need == kNoStack) {
          stacks.settle(node, best);
          _waiting.pop_back();
        }
        continue;
      }
      int rank = 0;
      if (_remaining.size() == base) {
        if (const auto last = apart(stacks.parent(node), stacks.end(node));
            last != kNoPlace) {
          if (_x.size() == x && _y.size() == y &&
              (_scanned.empty() || !scan(node, other) || !scan(node, best))) {
            if (_need != kNoStack) continue;
            std::ranges::copy(kids(stacks.way(node, other)),
                              std::back_inserter(_x));
            std::ranges::copy(kids(stacks.way(node, best)),
                              std::back_inserter(_y));
          }
          rank = tokens(x, y, last);
          if (_need != kNoStack) continue;
          _x.resize(x);
          _y.resize(y);
        }
        if (rank == 0)
          _remaining.push_back({cursor(node, other), cursor(node, best)});
      }
      if (rank == 0) rank = order(base);
      if (_need != kNoStack) continue;
      if (rank < 0) best = other;
      other = stacks.way(node, other).next;
    } while (!_waiting.empty());
    return stacks.ways(root);
  }

  // Last difference in length or rank between `parent` and `end`, or kNoPlace.
  [[nodiscard]] TextOffset apart(std::uint32_t parent, TextOffset end) const {
    if (_apart.empty()) return kNoPlace;
    const TextOffset begin =
        parent >= stacks.base() && parent != kNoStack ? stacks.end(parent) : 0;
    const auto past = std::ranges::lower_bound(_apart, end);
    return past == _apart.begin() || past[-1] < begin ? kNoPlace : past[-1];
  }
  std::span<const std::uint32_t> kids(const Derivation& way) const {
    return way.production == kNoProduction
               ? std::span<const std::uint32_t>{}
               : stacks.kids(way, t.productionSize[way.production]);
  }
  // Whether a node is a frame or a shifted token.
  [[nodiscard]] bool leaf(std::uint32_t node) const {
    return node < stacks.base() ||
           stacks.way(node, stacks.ways(node)).production == kNoProduction;
  }
  // The token a leaf shifted; none for a frame or a token of no text.
  [[nodiscard]] Token shifted(std::uint32_t node) const {
    if (node < stacks.base()) return {};
    const auto [state, end, held, heldEnd] = stacks.key(node);
    const Token token{text.src + heldEnd, held};
    return token.end == text.src + token.begin(text) ? Token{} : token;
  }

  // Children checked, or kNoStack on conflict. A checked shift counts as one.
  std::uint32_t& progress(std::uint32_t node, std::uint32_t way) {
    return _scanned[way ? _forest - way : node - stacks.base()];
  }

  // Even a shift without text advances the position. Matching the predecessor
  // and token at each end identifies the same sequence across reductions.
  bool agrees(std::uint32_t n) {
    const auto ref = _shifts.try_emplace(stacks.end(n), n).first->second;
    if (ref == n) return true;
    if (end_of(stacks.parent(n)) != end_of(stacks.parent(ref))) return false;
    const auto u = shifted(n), v = shifted(ref);
    return u.end == v.end && (!u.end || (u.begin(text) == v.begin(text) &&
                                         text.rank(u) == text.rank(v)));
  }

  // Stop at an unelected child or leave a conflicting shift to the token walk.
  bool scan(std::uint32_t node, std::uint32_t way) {
    auto& used = progress(node, way);
    const auto nodes = kids(stacks.way(node, way));
    for (; used < nodes.size(); ++used) {
      const auto n = nodes[nodes.size() - used - 1];
      if (n < stacks.base()) continue;
      const auto at = stacks.ways(n);
      const auto& made = stacks.way(n, at);
      auto& child = progress(n, at);
      if (made.production == kNoProduction) {
        if (!child) child = agrees(n);
        if (child) continue;
      } else if (made.next != kNoStack ||
                 child < t.productionSize[made.production]) {
        _need = n;
        return false;
      } else if (child != kNoStack)
        continue;
      used = kNoStack;
      return false;
    }
    return used != kNoStack;
  }

  // The lexer's choice at the first place the nodes of `_x` and `_y` above
  // `x` and `y` read different tokens: -1 for `_x`, 1 for `_y`, 0 where they
  // read the same up to `last`, tie, or part at tokens that begin apart. A
  // node made several ways is asked for, left on top.
  int tokens(std::size_t x, std::size_t y, TextOffset last) {
    _need = kNoStack;
    for (;;) {
      throwIfCancelled(stop);
      if (_x.size() == x || _y.size() == y) return 0;
      const std::uint32_t a = _x.back(), b = _y.back();
      if (a == b) {
        _x.pop_back();
        _y.pop_back();
        continue;
      }
      const bool leafA = leaf(a), leafB = leaf(b);
      const Token u = leafA ? shifted(a) : Token{},
                  v = leafB ? shifted(b) : Token{};
      if (leafA && u.end == nullptr) {
        _x.pop_back();
        continue;
      }
      if (leafB && v.end == nullptr) {
        _y.pop_back();
        continue;
      }
      if (leafA && leafB) {
        // Tokens that begin apart, or that both readings took past the last
        // place read apart, are no choice of the lexer.
        const auto past = [&](std::uint32_t n, Token w) {
          return stacks.end(n) -
                     static_cast<TextOffset>(w.end - text.src - w.begin(text)) >
                 last;
        };
        if (u.begin(text) != v.begin(text) || (past(a, u) && past(b, v)))
          return 0;
        if (u.end != v.end) return u.end > v.end ? -1 : 1;
        const auto rankU = text.rank(u), rankV = text.rank(v);
        if (rankU != rankV) return rankU < rankV ? -1 : 1;
        _x.pop_back();
        _y.pop_back();
        continue;
      }
      // Open the node that holds more text, else the one made later: it may
      // hold the other.
      const bool openA = !leafA && (leafB || stacks.end(a) > stacks.end(b) ||
                                    (stacks.end(a) == stacks.end(b) && a > b));
      auto& side = openA ? _x : _y;
      const auto& way = stacks.way(side.back(), stacks.ways(side.back()));
      if (way.next != kNoStack) {
        _need = side.back();
        return 0;
      }
      const auto children = kids(way);
      // Share shifts once the walk has copied as many nodes as there are
      // derivations.
      if (_copied < _forest && (_copied += children.size()) >= _forest)
        _scanned.resize(_forest);
      side.pop_back();
      std::ranges::copy(children, std::back_inserter(side));
    }
  }

  // The elected way of `node`, from its outermost production. A node with
  // several ways still is asked for.
  Cursor cursor(std::uint32_t node, std::uint32_t way = kNoStack) {
    if (way == kNoStack) {
      way = stacks.ways(node);
      if (way != 0 && way != kNoStack && stacks.way(node, way).next != kNoStack)
        _need = node;
    }
    if (way != kNoStack)
      return {node, way, 0, stacks.hops(t, _hops, node, stacks.way(node, way))};
    const std::uint32_t made = sole(node);
    const std::uint32_t under =
        made == kNoProduction ? kNoStack : stacks.parent(node);
    return {node, way, 0,
            under == kNoStack
                ? 0
                : t.derivation(_hops, stacks.state(under), made, 0)};
  }
  // The one production that made a frame, where its state tells it.
  [[nodiscard]] std::uint32_t sole(std::uint32_t node) const {
    return t.soleOf != nullptr && node != kNoStack && node < stacks.base()
               ? t.soleOf[stacks.state(node)]
               : kNoProduction;
  }
  [[nodiscard]] std::uint32_t production(const Cursor& c) const {
    if (c.unit(t)) return t.unitProduction(c.list, c.level);
    return c.way == kNoStack ? sole(c.node)
                             : stacks.way(c.node, c.way).production;
  }
  // Where the text of a node ends: a frame's is read before the readings begin.
  [[nodiscard]] TextOffset end_of(std::uint32_t node) const {
    return node != kNoStack && node >= stacks.base() ? stacks.end(node)
                                                     : _origin;
  }
  // The first child of a nonempty production.
  Cursor first(const Cursor& c) {
    throwIfCancelled(stop);
    if (c.unit(t)) return c.inner();
    return cursor(kids(stacks.way(c.node, c.way)).back());
  }
  // The length and base of a fold with a single derivation.
  struct Fold {
    std::uint32_t revision = 0;
    std::uint32_t count = 0;
    std::uint32_t base = kNoStack;
    std::uint32_t level = 0;
  };
  // Count only the recursive steps. A base needs no cache entry.
  std::pair<std::size_t, Cursor> turns(Cursor c, std::uint32_t p) {
    std::size_t count = 0;
    _counted.clear();
    for (; c.way != kNoStack && _need == kNoStack && p != kNoProduction &&
           (t.productionOrder[p] & 5) == 1;
         p = production(c)) {
      if (c.level == 0 && stacks.way(c.node, c.way).next == kNoStack &&
          stacks.ways(c.node) == c.way) {
        const std::size_t at = c.node - stacks.base();
        if (at >= _folds.size()) _folds.resize(at + 1);
        const Fold& known = _folds[at];
        if (known.count && (known.revision == kNoStack ||
                            known.revision == stacks.revision())) {
          count += known.count;
          c = cursor(known.base);
          c.level = known.level;
          break;
        }
        _counted.emplace_back(at, count);
      }
      ++count;
      c = first(c);
    }
    if (_need == kNoStack)
      for (const auto& [at, before] : _counted) {
        throwIfCancelled(stop);
        _folds[at] = {at < _frozen ? kNoStack : stacks.revision(),
                      static_cast<std::uint32_t>(count - before), c.node,
                      c.level};
      }
    return {count, c};
  }

  // Where a fold stops and another goes on with the turn `past`, each to its
  // own end under a node of state `over`: 1 where the one that goes on is
  // preferred, -1 where the other is with what it reads on, which the state
  // tells the beginning of; 0 where nothing tells yet.
  int ahead(const Cursor& past, std::uint32_t over) {
    const std::uint32_t turn = t.turnOf[over];
    if (turn == kNoProduction) return 1;
    const std::uint32_t mine = production(past);
    if (turn == kSomeProduction || past.unit(t)) return 0;
    if (mine != turn)
      return t.productionOrder[mine] < t.productionOrder[turn] ? 1 : -1;
    const std::uint32_t via = t.turnVia[over];
    const std::size_t size = t.productionSize[mine];
    if (via == kNoProduction || size < 2) return 0;
    const Cursor second =
        cursor(stacks.kids(stacks.way(past.node, past.way), size)[size - 2]);
    if (_need != kNoStack || second.way == kNoStack) return 0;
    const std::uint32_t read = production(second);
    if (read == kNoProduction || read == via ||
        (t.productionOrder[read] & 3) != 0)
      return 0;
    return t.productionOrder[read] < t.productionOrder[via] ? 1 : -1;
  }

  // Compare the pending siblings above this ballot's base, resuming at the
  // first unresolved child after its own ballot elects a way.
  int order(std::size_t base) {
    _need = kNoStack;
    if (_verdictsOf != stacks.revision()) {
      // A new table: clearing one rezeroes every bucket it ever had.
      if (!_verdicts.empty()) _verdicts = decltype(_verdicts){};
      _verdictsOf = stacks.revision();
    }
    while (_remaining.size() > base) {
      throwIfCancelled(stop);
      const auto item = _remaining.back();
      int rank = item.rank;
      if (rank == 0) {
        _remaining.pop_back();
        const auto pending = _remaining.size();
        const auto x =
            item.left.way == kNoStack ? cursor(item.left.node) : item.left;
        const auto y =
            item.right.way == kNoStack ? cursor(item.right.node) : item.right;
        rank = _need == kNoStack ? compare(x, y, item.over, item.turn) : 0;
        if (_need != kNoStack) {
          _remaining.resize(pending);
          _remaining.push_back(item);
          return 0;
        }
        if (!rank) continue;
      }
      // The rank is that of every pair of folds whose bases were being
      // compared.
      while (_remaining.size() > base) {
        const auto& pair = _remaining.back();
        if (pair.rank)
          _verdicts.try_emplace(Folds{pair.left, pair.right}, rank);
        _remaining.pop_back();
      }
      return rank;
    }
    return 0;
  }

  int compare(Cursor x, Cursor y, std::uint32_t over, bool folded) {
    for (;;) {
      // A frame is known by the one production that makes its symbol, if any.
      auto px = production(x);
      auto py = production(y);
      const bool frame = (x.way == kNoStack && px == kNoProduction) ||
                         (y.way == kNoStack && py == kNoProduction);
      if (!folded && (frame || (px != kNoProduction &&
                                (t.productionOrder[px] & 3) != 0))) {
        // A left recursion reads as its fold, told apart from the base on:
        // one that goes on where the other stops is preferred. Of two folds
        // that end apart, the bases compare first; where they tie, the one
        // that ends further goes on.
        const TextOffset endX = end_of(x.node), endY = end_of(y.node);
        if (over == kNoStack && !frame && endX != endY &&
            ((t.productionOrder[px] |
              (py == kNoProduction ? 0 : t.productionOrder[py])) &
             2) != 0) {
          if (!_verdicts.empty())
            if (const auto known = _verdicts.find({x, y});
                known != _verdicts.end())
              return known->second;
          const Cursor baseX = turns(x, px).second;
          const Cursor baseY = turns(y, py).second;
          if (_need != kNoStack) return 0;
          const int further = endX > endY ? -1 : 1;
          if (baseX == baseY) return further;
          _remaining.push_back({x, y, false, kNoStack, further});
          x = baseX;
          y = baseY;
        } else {
          const std::size_t countX = turns(x, px).first;
          const std::size_t countY = turns(y, py).first;
          if (_need != kNoStack) return 0;
          Cursor past{};
          for (std::size_t i = countY; i < countX; ++i)
            past = std::exchange(x, first(x));
          for (std::size_t i = countX; i < countY; ++i)
            past = std::exchange(y, first(y));
          if (x == y && countX == countY) return 0;
          if (x == y)
            return (countX > countY ? -1 : 1) *
                   (over == kNoStack ? 1 : ahead(past, over));
          for (auto rest = std::min(countX, countY); rest != 0; --rest) {
            const Cursor a = first(x), b = first(y);
            if (a == b) break;
            _remaining.push_back({x, y, true});
            x = a;
            y = b;
          }
        }
        // Bases that read their prefixes compare those afresh, then the rest.
        px = production(x);
        py = production(y);
        if (x.way != kNoStack && y.way != kNoStack && px != kNoProduction &&
            py != kNoProduction &&
            (t.productionOrder[px] & t.productionOrder[py] & 4) != 0) {
          _remaining.push_back({x, y, true});
          x = first(x);
          y = first(y);
          if (_need != kNoStack) return 0;
          over = kNoStack;
          continue;
        }
        folded = true;
      }
      if (px == kNoProduction || py == kNoProduction) return 0;
      // Equally ranked copies of one shape compare their children's choices.
      if (px != py && (t.productionOrder[px] != t.productionOrder[py] ||
                       t.productionSize[px] != t.productionSize[py])) {
        if (t.productionOrder[px] != t.productionOrder[py])
          return t.productionOrder[px] < t.productionOrder[py] ? -1 : 1;
        // Of equally ranked forms of different shapes, the one that reads on.
        const TextOffset endX = end_of(x.node), endY = end_of(y.node);
        return endX > endY ? -1 : 1;
      }
      const bool skipFirst = folded && (t.productionOrder[px] & 1);
      const bool unitX = x.unit(t), unitY = y.unit(t);
      // A frame keeps no children.
      if ((x.way == kNoStack && !unitX) || (y.way == kNoStack && !unitY))
        return 0;
      if (!unitX && !unitY) {
        // Compare the leftmost child first.
        const auto size = t.productionSize[px];
        const auto kx = stacks.kids(stacks.way(x.node, x.way), size);
        const auto ky = stacks.kids(stacks.way(y.node, y.way), size);
        for (std::size_t i = 0; i < size - skipFirst; ++i)
          if (kx[i] != ky[i]) _remaining.push_back({{kx[i]}, {ky[i]}});
        return 0;
      }
      if (skipFirst) return 0;
      x = unitX ? x.inner()
                : Cursor{stacks.kids(stacks.way(x.node, x.way), 1).front()};
      y = unitY ? y.inner()
                : Cursor{stacks.kids(stacks.way(y.node, y.way), 1).front()};
      if (!unitX || !unitY) {
        _remaining.push_back({x, y});
        return 0;
      }
      throwIfCancelled(stop);
      folded = false;
      over = kNoStack;
    }
  }

  const Tables& t;
  const Machine& text;
  Cactus& stacks;
  const CancellationToken& stop;
  // The places readings took different tokens from, ascending, and the
  // nodes of the two derivations whose tokens are compared.
  static constexpr TextOffset kNoPlace = ~TextOffset{0};
  TextOffset _origin = 0;
  std::vector<TextOffset> _apart;
  std::vector<std::uint32_t> _x, _y;
  // A suspended election keeps its comparisons and token walks above these
  // offsets.
  std::uint32_t _need = kNoStack;
  struct Ballot {
    std::uint32_t node, best, other;
    std::size_t base, x, y;
  };
  std::vector<Ballot> _waiting;
  // Unread siblings in the elected forest. Its child storage is fixed during a
  // plan.
  std::vector<std::span<const std::uint32_t>> _open;
  // Later siblings or outer turns, in reverse reading order. One with a
  // `rank` gives it without comparing, once those above it tie.
  struct Comparison {
    Cursor left, right;
    bool turn = false;
    std::uint32_t over = kNoStack;
    int rank = 0;
  };
  std::vector<Comparison> _remaining;
  // Ranks of folds that end apart, valid for one revision of the forest.
  struct Folds {
    Cursor x, y;
    bool operator==(const Folds&) const = default;
    struct Hash {
      std::size_t operator()(const Folds& f) const {
        const auto key = [](Cursor c) {
          return ((c.node * 16777619u) ^ c.way) * 16777619u ^ c.level;
        };
        return (key(f.x) * 16777619u) ^ key(f.y);
      }
    };
  };
  std::unordered_map<Folds, int, Folds::Hash> _verdicts;
  std::uint32_t _verdictsOf = 0;
  Tables::HopCache _hops{};
  // Cached folds by node and the slots to fill when the walk reaches its base.
  std::size_t _frozen = 0;
  std::vector<Fold> _folds;
  std::vector<std::pair<std::uint32_t, std::size_t>> _counted;
  std::size_t _copied = 0, _forest = 0;
  std::vector<std::uint32_t> _scanned;
  std::unordered_map<TextOffset, std::uint32_t> _shifts;
};

}  // namespace

struct Machine::Lookahead {
  explicit Lookahead(const Machine& text) : election(text, stacks) {
    // Room for the readings of a common split, taken at once.
    live.reserve(8);
    next.reserve(8);
    routes.entries.reserve(8);
  }

  struct Lexed {
    const char* at = nullptr;
    std::uint16_t mode = kNoToken;
    bool atCut = false;
    TextOffset reach = 0;
    Token token{};
  };

  Cactus stacks;
  Election election;
  std::vector<Ahead> live, next;
  Forks forks;
  // The ways down the stack and the tokens shared by their lexer modes.
  Routes routes;
  std::array<Lexed, 8> tokens{};
  std::unordered_map<TextOffset, Token> others;
  // The readings that fell in each of the last real token positions; the
  // nodes they stood on still to walk, and per node the last walk that met it.
  std::array<std::vector<Ahead::Trace>, kValidateShifts> falls;
  std::vector<std::uint32_t> stood;
  std::vector<std::uint32_t> walked;
  std::uint32_t walk = 0;
  // The furthest plan of a fully refused window on the machine's stack.
  struct Furthest {
    std::vector<std::uint32_t> plan;
    const char* at = nullptr;
    Token tok{nullptr, 0};
    std::size_t depth = 0;
    std::size_t shifts = 0;
  } furthest;
};

Cactus::Pushed Cactus::push_group(std::uint32_t state, std::uint32_t parent,
                                  Place place, std::uint64_t heldHead,
                                  TextOffset heldEnd, Derivation made,
                                  std::size_t count, const Explorer& x) {
  Routes& routes = *x.options.routes;
  auto* search = x.text.lookahead;
  if (_groupRest == 0 && _group.size() > 1 && search &&
      &search->stacks == this && search->election.sharing(made.production)) {
    // The last pop exposed equal states. Only coalesce single parents over
    // the same stack, keeping both whenever their prefixes cannot be ordered.
    auto keep = _group.begin();
    for (auto next = keep + 1; next != _group.end(); ++next) {
      auto a = keep->under, b = next->under;
      if (a >= _base && b >= _base && this->parent(a) == this->parent(b) &&
          ((_nodes[a - _base].tag | _nodes[b - _base].tag) &
           (kStands | kWith)) == 0) {
        const bool later = end(b) > end(a);
        if (later) std::swap(a, b);
        if (search->election.preferred(a, b,
                                       std::max(keep->node, next->node))) {
          if (later) *keep = *next;
          continue;
        }
      }
      *++keep = *next;
    }
    _group.erase(keep + 1, _group.end());
  }
  const auto prefix = count - _groupRest - 1;
  const Pushed all = push(state, parent, place, heldHead, heldEnd, made, count);
  const auto group = first_of(all.node);
  for (const Member& member : _group) {
    if (_groupRest != 0 && this->state(member.under) != this->state(parent)) {
      routes.forks.push_back(
          routes.pin(member.node, first_of(member.node), kNoStack));
      continue;
    }
    made.kids = static_cast<std::uint32_t>(_kids.size());
    // Every member follows the original parents down to the shared fork.
    auto above = routes.top;
    for (auto left = prefix; left != 0; --left) {
      _kids.push_back(above);
      above = this->parent(above);
    }
    auto node = member.node;
    _kids.push_back(node);
    for (auto left = _groupRest; left != 0; --left) {
      node = this->parent(node);
      if (node >= _base) _nodes[node - _base].tag |= kPassed;
      _kids.push_back(node);
    }
    push(state, member.under, place, heldHead, heldEnd, made, count, group);
  }
  _group.clear();
  return all;
}

Token Machine::lookahead_token(const char* p, std::uint16_t mode) {
  auto& tokens = lookahead->tokens;
  auto& read = tokens[mode % tokens.size()];
  if (read.at == p && read.mode == mode) {
    observe_end(read.atCut);
    scanReach = std::max(scanReach, read.reach);
    return read.token;
  }
  const auto before = endReads;
  const auto reach = std::exchange(scanReach, 0);
  const Token token = t.modes[mode].read(*this, p, mode);
  read = {p, mode, endReads != before, scanReach, token};
  scanReach = std::max(reach, scanReach);
  return token;
}

void resolve(Machine& text, std::span<const Frame> stack,
             std::span<const std::uint32_t> above, const char* at, Token tok,
             Indented indented, std::uint32_t first, std::uint32_t count,
             std::uint32_t rereads, std::vector<std::uint32_t>& plan,
             ResolveOptions options) {
  if (text.lookahead == nullptr) text.lookahead = new Machine::Lookahead(text);
  auto& [stacks, election, live, next, forks, routes, tokens, others, falls,
         stood, walked, walk, furthest] = *text.lookahead;
  stacks.clear(stack, above);
  const std::uint32_t top = stacks.base() - 1;
  if (rereads) {
    const Followed arms = followed(text, stacks, {top, 0, at, tok, indented},
                                   first, count, rereads);
    first = arms.begin;
    count = arms.end - arms.begin;
    if (!arms.fallback && count == 1) {
      plan.assign(1, first);
      return;
    }
    stacks.round();
  }
  // Swapping the buffers preserves the last survivor if every reading joins.
  const Ahead* left = nullptr;
  Ahead::Trace rejected{kNoStack, kNoStack, kNoStack};
  bool atCaret = false;
  // due counts the real shifts left until the latest refusal expires.
  std::size_t round = 0;
  std::uint8_t due = 0;
  // Until the readings catch up, only starts beyond the first need the table.
  std::size_t shifts = 0;
  TextOffset start = 0;
  Token took{};
  live.clear();
  if (!others.empty()) others = decltype(others){};
  forks.clear();
  routes.entries.clear();
  routes.share = options.share;
  election.clear(static_cast<TextOffset>(at - text.src));
  for (std::uint32_t arm = first; arm < first + count; ++arm) {
    const auto choice = stacks.choose(arm, kNoStack, kNoStack);
    live.emplace_back(Reading{top, arm, at, tok, indented}, choice, choice);
  }
  for (auto& group : falls) group.clear();
  routes.propagation =
      count == 1 ? Routes::Propagation::off : Routes::Propagation::allowed;
  Explorer x(text, stacks, {}, {.routes = &routes});
  const char* back = at;
  for (;;) {
    if (text.explored > options.limit) [[unlikely]]
      return;
    // Only readings at the earliest position take a token this round.
    next.clear();
    bool accepted = false;
    bool apart = false;
    // Prefer a refusal at the caret, then the one furthest into the text.
    const char* fallen = nullptr;
    for (const Ahead& from : live) {
      if (from.done || from.at != back) {
        next.emplace_back(from).stepped = false;
        apart = true;
        continue;
      }
      routes.pins.clear();
      x.reading() = from;
      x.arm = from.arm;
      x.invented = from.invented;
      auto path = from.path;
      const auto choose = [&] {
        x.arm = stacks.choose(x.resume, path, x.arm);
        if (path != kNoStack) path = x.arm;
      };
      Routes::Again again{};
      for (;;) {
        throwIfCancelled(text.stop);
        x.events = 0;
        Exit exit = step_down(x, again);
        if (routes.propagation == Routes::Propagation::followed) {
          path = kNoStack;
          routes.propagation = Routes::Propagation::allowed;
        }
        Followed arms{};
        if (exit == Exit::split) {
          // Keep the selected parent before a reread borrows the same stacks.
          again = {.pin = routes.save(stacks)};
          arms = followed(text, stacks, x, x.arms, x.armCount, x.rereads);
          if (arms.fallback && !forks.enter(x, x.arms, routes.entries.size()))
            exit = Exit::joined;
        }
        // A forced reread owns only the forced prefix up to the next decision.
        if (count == 1 && (exit == Exit::joined || !arms.fallback ||
                           arms.end - arms.begin != 1)) {
          if (exit != Exit::joined) election.plan({x.node, x.arm, path}, plan);
          return;
        }
        if (exit == Exit::refused) {
          const auto& trace = falls[round].emplace_back(x.node, x.arm, path);
          due = kValidateShifts;
          const bool caret = x.tok.terminal() == text.ended;
          if (!fallen || (caret != atCaret ? caret : x.at > fallen)) {
            rejected = trace;
            atCaret = caret;
            fallen = x.at;
          }
        } else if (exit == Exit::split && arms.begin != arms.end) {
          x.resume = arms.begin + 1;
          if (x.resume < arms.end)
            routes.entries.emplace_back(x.reading(), x.arm, x.invented, again,
                                        path, arms.end);
          x.resume = arms.begin;
          choose();
          continue;
        } else if (exit == Exit::shifted || exit == Exit::accepted) {
          auto& r = next.emplace_back(x.reading(), x.arm, path, x.invented,
                                      exit == Exit::accepted);
          const Token taken = x.taken;
          if (r.done)
            accepted = apart = true;
          else if (const auto begin = taken.begin(text);
                   taken.end != text.src + begin) {
            if (took.end && took.end != taken.end) apart = true;
            r.stepped = taken.terminal() != text.t.indentTerminal;
            Token& place = took.end && start != begin ? others[begin] : took;
            if (!place.end) {
              if (!took.end) start = begin;
              place = taken;
              shifts += r.stepped;
            } else if (place.end != taken.end ||
                       (place.head != taken.head &&
                        text.rank(place) != text.rank(taken))) {
              election.readApart(begin + r.invented);
            }
          } else
            apart = true;
        }
        if (!forks.pending(routes)) break;
        auto& branch = routes.entries.back();
        x.reading() = branch.reading;
        x.arm = branch.arm;
        x.invented = branch.invented;
        path = branch.path;
        again = branch.again;
        if (branch.armEnd != 0) {
          choose();
          if (++branch.reading.resume < branch.armEnd) continue;
        }
        routes.entries.pop_back();
      }
    }
    live.swap(next);
    if (accepted && live.size() > 1) {
      // Keep the elected reading among those that reached the end of the text.
      const auto first = std::ranges::find_if(live, &Ahead::done);
      const auto end =
          std::remove_if(first + 1, live.end(), [&](const Ahead& other) {
            if (!other.done) return false;
            if (election.before(other.node, first->node)) *first = other;
            return true;
          });
      live.erase(end, live.end());
    }
    if (live.empty()) {
      if (text.ended != kEndOfInput && !election.pruned.empty()) return;
      if (fallen) left = nullptr;
      break;
    }
    left = &live.front();
    if (due != 0 && left->stepped) {
      if (++round == falls.size()) round = 0;
      falls[round].clear();
      --due;
    }
    // A sole unbranched reading can win early if we record the shifts still
    // owed.
    if (live.size() == 1 && (left->done || ((due == 0 || options.owed) &&
                                            !stacks.forks(left->node)))) {
      if (due != 0 && !left->done) {
        auto& after = (*options.owed)[due - 1];
        after =
            std::max(after, static_cast<TextOffset>(left->at - text.src) + 1u);
      }
      break;
    }
    stacks.round();
    // Readers that shifted to the same token end need no second pass.
    back = left->at;
    if (apart) {
      back = text.end;
      const char* front = text.src;
      for (const Ahead& r : live) {
        if (r.done) continue;
        back = std::min(back, r.at);
        front = std::max(front, r.at);
      }
      if (front != back) {
        for (const Ahead& r : live)
          if (!r.done && r.at != back) stacks.wait(r.node);
        continue;
      }
    }
    // Once the readings catch up, no recorded start can recur.
    took.end = nullptr;
    if (options.share && !accepted) election.freeze(live.size() == 1);
  }
  election.plan(left ? left->trace() : rejected, plan);
  if (live.empty()) {
    if (text.ended != kEndOfInput &&
        (left ? left->tok.terminal() == text.ended : atCaret)) {
      text.forked = std::min(text.forked, tok.begin(text));
    } else {
      if (above.empty() && stack.data() == text.frames) {
        furthest.plan.assign(plan.begin(), plan.end());
        furthest.at = at;
        furthest.tok = tok;
        furthest.depth = stack.size();
        furthest.shifts = shifts;
      }
      // Leave recovery at the last choice shared by the recently refused
      // readings, and by the readings each stood for.
      if (++walk == 0) {
        std::ranges::fill(walked, 0);
        walk = 1;
      }
      walked.resize(stacks.size());
      const auto met = [&](std::uint32_t node) {
        return std::exchange(walked[node - stacks.base()], walk) == walk;
      };
      Election::Compared compared;
      for (std::size_t i = 1; i <= falls.size(); ++i)
        for (const Ahead::Trace& fallen : falls[(round + i) % falls.size()]) {
          if (plan.empty()) break;
          plan.resize(
              std::min(plan.size(), election.shared(fallen, plan, compared)));
          stood.assign(1, fallen.node);
          while (!stood.empty() && !plan.empty()) {
            std::uint32_t node = stood.back();
            stood.pop_back();
            for (; node != kNoStack && node >= stacks.base() && !met(node);
                 node = stacks.parent(node))
              stacks.others(node, [&](std::uint32_t other) {
                const Ahead::Trace stands{other, kNoStack, kNoStack};
                plan.resize(std::min(plan.size(),
                                     election.shared(stands, plan, compared)));
                stood.push_back(other);
              });
          }
        }
      // Replay without sharing only if a discarded prefix could shorten the
      // plan.
      for (const auto node : election.pruned) {
        if (plan.empty()) break;
        if (election.shared({node, kNoStack, kNoStack}, plan, compared) <
            plan.size()) {
          plan.clear();
          return;
        }
      }
      election.pruned.clear();
    }
  }
}

// What the conditions of a text found: per stack of states and place, whether
// the text read on from there makes its condition hold. It serves one end of
// text.
struct Machine::Conditions {
  std::uint64_t steps = 0;
  // An initial state and its held token, or a stack node after a shift (from ==
  // kNoStack).
  struct Place {
    std::uint32_t stateOrNode;
    TextOffset end;
    Indented indented;
    TextOffset from = kNoStack;
    std::uint64_t token = 0;
    bool operator==(const Place&) const = default;
  };
  struct Hash {
    std::size_t operator()(const Place& p) const {
      return join_hash(p.stateOrNode, p.indented.level, p.end,
                       p.token ^ (std::uint64_t{p.indented.bracket} << 48),
                       p.from);
    }
  };
  struct Open {
    Reading reading;
    std::uint32_t trail;
    std::uint32_t tokens;
  };
  struct Asked {
    PredicateResult* result;
    std::size_t first;
    std::uint64_t observedFrom;
    std::set<SplitSite> seen{};
  };
  struct Suffix {
    Place place;
    std::uint32_t prior;
    std::uint64_t observedFrom;
  };
  std::vector<Suffix> trail;
  std::vector<Open> open;
  std::vector<Asked> asked;
  Cactus stacks;
  std::unordered_map<Place, PredicateResult, Hash> found;
  // The first unresolved request of a step. Entries stay in place as the table
  // grows.
  decltype(found)::value_type* wanted = nullptr;
};

std::uint64_t Machine::split_steps() const {
  return conditions ? explored - conditions->steps : explored;
}

void Machine::read_to(const char* to, std::uint16_t ending) {
  if (end != to) {
    mark = stop.stop_possible() ? src : to;
    readers.clear();
  }
  end = to;
  ended = ending;
  blankLine = nullptr;
  if (lookahead) {
    lookahead->tokens = {};
    lookahead->furthest.plan.clear();
  }
  stretches.erase(stretches.begin(),
                  stretches.lower_bound(std::uint64_t{kNoToken} << 48));
  if (matchings) matches() = MatchCache{};
  settled.clear();
  if (conditions != nullptr) {
    conditions->stacks.clear();
    conditions->found.clear();
  }
}

Machine::~Machine() {
  delete conditions;
  delete lookahead;
}

// The tokens a condition reads before it asks what was found of the rest: a
// condition is short.
constexpr std::uint32_t kAskedAfter = 3;

bool Machine::reads(std::uint32_t state, const char* from, Token tok,
                    Indented indented) {
  if (conditions == nullptr) conditions = new Conditions;
  Conditions& kept = *conditions;
  Cactus& stacks = kept.stacks;
  const Conditions::Place initial{state, static_cast<TextOffset>(tok.end - src),
                                  indented, static_cast<TextOffset>(from - src),
                                  tok.head};
  // A step can ask several questions. Solve its first unknown before retrying
  // it.
  const auto [hit, fresh] = kept.wanted
                                ? std::pair{kept.found.find(initial), false}
                                : kept.found.try_emplace(initial);
  if (!fresh) {
    if (hit == kept.found.end()) return false;
    observe_end(hit->second.atCut);
    return hit->second.value;
  }
  kept.wanted = &*hit;
  if (!kept.asked.empty()) return false;
  const auto initialSteps = explored;
  // Each question owns the alternatives above its stack boundary.
  // Its initial false answer breaks cycles until an alternative succeeds.
  auto& open = kept.open;
  auto& asked = kept.asked;
  auto& trail = kept.trail;
  trail.clear();
  // Synthetic and replaced tokens keep their identity; lexical tokens are
  // read in the condition's mode.
  const auto ask = [&] {
    auto& [at, result] = *std::exchange(kept.wanted, nullptr);
    const auto s = at.stateOrNode;
    const auto before = endReads;
    const Token next{src + at.end, at.token};
    Token first = next;
    if (const auto mode = t.readMode(s, at.indented.muted());
        mode != kNoToken && (next.head & kReplaced) == 0 &&
        (next.terminal() == kEndOfInput ||
         (next.terminal() != t.indentTerminal &&
          next.terminal() != t.dedentTerminal))) {
      const Token read =
          observed(t.modes[mode].read(*this, src + next.begin(*this), mode));
      if (read.begin(*this) != next.begin(*this) || read.end == next.end)
        first = read;
    }
    asked.push_back({&result, open.size(), before});
    const auto node = stacks.intern(s, kNoStack);
    open.push_back(
        {{node, 2 * s + 1, src + at.from, first, at.indented}, kNoStack, 0});
  };
  ask();
  for (;;) {
    auto& a = asked.back();
    bool holds = false;
    throwIfCancelled(stop);
    if (open.size() > a.first) {
      auto& o = open.back();
      const Reading& r = o.reading;
      std::uint32_t link = o.trail;
      // After a shift, what follows is told by its states and its place.
      std::optional<bool> told;
      if (o.tokens >= kAskedAfter && r.resume == 2 * stacks.state(r.node)) {
        const Conditions::Place at{r.node, static_cast<TextOffset>(r.at - src),
                                   r.indented};
        if (const auto known = kept.found.find(at); known != kept.found.end()) {
          observe_end(known->second.atCut);
          told = known->second.value;
        } else {
          trail.push_back({at, link, endReads});
          link = static_cast<std::uint32_t>(trail.size() - 1);
        }
      }
      if (!told) {
        Explorer x(*this, stacks, r);
        const Exit exit = x.step();
        observed(exit == Exit::shifted ? x.taken : x.tok);
        Followed arms{};
        if (exit == Exit::split && kept.wanted == nullptr)
          arms = followed(*this, stacks, x, x.arms, x.armCount, x.rereads);
        if (kept.wanted != nullptr) {
          ask();
          continue;
        }
        if (exit == Exit::shifted) {
          o = {x.reading(), link, o.tokens + 1};
          continue;
        }
        if (exit == Exit::split || exit == Exit::joined) {
          const auto tokens = o.tokens;
          open.pop_back();
          if (exit == Exit::split && a.seen.insert(x.site(x.arms)).second) {
            Reading next = x.reading();
            for (auto arm = arms.end; arm-- > arms.begin;) {
              next.resume = arm;
              open.push_back({next, kNoStack, tokens});
            }
          }
          continue;
        }
        told = exit == Exit::accepted;
      }
      for (; link != kNoStack; link = trail[link].prior) {
        throwIfCancelled(stop);
        kept.found[trail[link].place] = {*told,
                                         endReads != trail[link].observedFrom};
      }
      if (!*told) {
        open.pop_back();
        continue;
      }
      holds = true;
    }
    // The condition is known: the reading that waits for it goes on.
    *a.result = {holds, endReads != a.observedFrom};
    open.resize(a.first);
    asked.pop_back();
    if (asked.empty()) {
      kept.steps += explored - initialSteps;
      return holds;
    }
  }
}

Prediction predict_prefix(Machine& m, std::span<const PrefixArm> arms,
                          const std::uint8_t* rows, const char* at, bool sole) {
  // Only the arms of tied terminals tell a token several terminals read.
  if (m.tok.hasGroup() && arms.front().terminal == kNoToken) return {};
  std::uint32_t chosen = kNoStack;
  Token token{nullptr, 0};
  Token next{};
  for (const PrefixArm& arm : arms) {
    if (arm.mode != kNoPlan) {
      next = m.t.modes[arm.mode].read(m, at, arm.mode);
      if (next.hasGroup()) return {};
    }
    const unsigned shifts = rows[arm.shifts + next.terminal()];
    if (shifts == 0) {
      sole &= next.terminal() == m.t.terminalCount;
      continue;
    }
    if (arm.terminal != kNoToken &&
        !m.takes_tied(m.tok, arm.terminal, m.under()))
      continue;
    // Several readers may prove the same outer arm.
    if (shifts == 1 || next.end <= m.src + next.begin(m) ||
        (token.end && chosen != arm.arm))
      return {};
    token = next;
    chosen = arm.arm;
  }
  if (chosen == kNoStack) return {};
  return {m.arms + chosen,
          sole ? static_cast<TextOffset>(token.end - m.src) : 0, true};
}

std::uint32_t arm(Machine& m, Prediction* prediction, Owed* owed) {
  // A plan made for another split says nothing of this one.
  if (m.planned != m.plan.size() &&
      (m.plan[m.planned] < m.arms || m.plan[m.planned] >= m.arms + m.armCount))
    m.planned = m.plan.size();
  if (m.planned == m.plan.size()) {
    m.plan.clear();
    m.planned = 0;
    if (prediction && m.t.predict) {
      *prediction = m.t.predict(m);
      if (prediction->arm != kNoStack) return prediction->arm;
    }
    for (bool share = true;; share = false) {
      resolve(m, {m.frames, m.top}, {}, m.at, m.tok, m.indented, m.arms,
              m.armCount, m.rereads, m.plan, {.owed = owed, .share = share});
      if (!m.plan.empty()) break;
      if (m.lookahead->election.pruned.empty()) return kNoStack;
      owed = nullptr;
    }
  }
  return m.plan[m.planned++];
}

bool follow_furthest(Machine& m) {
  if (m.lookahead == nullptr) return false;
  auto& f = m.lookahead->furthest;
  if (f.plan.empty() || f.at != m.at || f.tok.end != m.tok.end ||
      f.tok.head != m.tok.head ||
      f.depth != static_cast<std::size_t>(m.top - m.frames) ||
      f.shifts < kValidateShifts || f.plan.front() < m.arms ||
      f.plan.front() >= m.arms + m.armCount)
    return false;
  m.plan.swap(f.plan);
  m.planned = 0;
  f.plan.clear();
  return true;
}

bool takes(Machine& text, Cactus& stacks, const Reading& from,
           std::uint32_t first, std::uint32_t count, std::uint16_t terminal,
           Token* shifted) {
  // A query walks down the way each reading pins.
  struct Query {
    Token token;
    std::uint16_t terminal;
    Walk<Routes::Again> walk{};
    Token found{};
    bool matched = false;
  };
  // A query that waits for whether the ordinary actions of `split` take its
  // token.
  struct Pending {
    Query parent;
    Explorer split;
    std::map<SplitSite, std::optional<bool>>::iterator answer;
  };
  Query q{from.tok, terminal};
  // Read the initial arms in order, stacking only the paths they open.
  const auto end = first + count;
  std::vector<Pending> pending;
  std::map<SplitSite, std::optional<bool>> answers;
  Routes routes;
  const auto branch = [&](const Explorer& x, bool taken) {
    q.walk.branch(x, followed(x.arms, x.armCount, x.rereads, taken), {});
  };
  for (;;) {
    const bool empty = q.walk.open.empty();
    if ((q.matched && q.terminal == kNoToken) ||
        (empty && (!pending.empty() || first == end))) {
      const bool taken = q.matched;
      if (pending.empty()) {
        if (taken && shifted) *shifted = q.found;
        return taken;
      }
      auto& parent = pending.back();
      parent.answer->second = taken;
      q = std::move(parent.parent);
      branch(parent.split, taken);
      pending.pop_back();
      continue;
    }
    throwIfCancelled(text.stop);
    Explorer x(text, stacks, empty ? from : q.walk.open.back().reading,
               {.routes = &routes, .keepShift = false});
    Routes::Again again;
    if (empty) {
      x.resume = first++;
    } else {
      again = q.walk.open.back().context;
      q.walk.open.pop_back();
    }
    const Exit exit = step_down(x, again);
    for (const Routes::Entry& way : routes.entries)
      q.walk.open.push_back({way.reading, way.again});
    routes.entries.clear();
    const auto same = [&](Token tok) {
      return tok.end == q.token.end && tok.begin(text) == q.token.begin(text) &&
             ((tok.head ^ q.token.head) & (kReplaced | kMixedIndent)) == 0 &&
             ((tok.terminal() == q.token.terminal() &&
               ((tok.head ^ q.token.head) & kLiteralBranch) == 0) ||
              ((tok.head & kTold) && !(q.token.head & kTold) &&
               text.rank(tok) == text.rank(q.token)));
    };
    if (exit == Exit::accepted && q.terminal == kNoToken) q.matched = true;
    // Each reading shifts the token it reads itself; of `terminal`, the
    // longest.
    if (exit == Exit::shifted && x.taken.begin(text) == q.token.begin(text)) {
      if (q.terminal == kNoToken) {
        q.matched = same(x.taken);
      } else if (x.taken.terminal() == q.terminal &&
                 (!q.found.end || x.taken.end > q.found.end)) {
        q.found = x.taken;
        q.matched = true;
      }
    }
    if (exit != Exit::split || !q.walk.first(x)) continue;
    // Only ordinary actions establish this answer: a fallback reads the held
    // token again or inserts one before it. Otherwise a query of its own
    // tells whether they take it.
    if (!x.rereads || (q.terminal == kNoToken && same(x.tok))) {
      branch(x, true);
      continue;
    }
    const auto [answer, fresh] =
        answers.try_emplace(x.site(x.arms), std::nullopt);
    if (fresh) {
      pending.push_back({std::move(q), x, answer});
      q = {x.tok, kNoToken};
      branch(x, true);
    } else if (answer->second) {
      branch(x, *answer->second);
    }
  }
}

namespace {

// Whether the record counts as a real token: a leaf with text that, where the
// language has indentation, is not made of blanks alone as an indent is.
bool real(const Machine& m, const CstNode& node) {
  return node.subtreeSize == 1 && !node.isHidden() && node.end != node.begin &&
         (m.t.indentTerminal == 0 ||
          !std::all_of(m.src + node.begin, m.src + node.end, [](char c) {
            return c == ' ' || c == '\t' || c == '\f' || c == '\v';
          }));
}

// Check the outstanding elections against the last real tokens of the refused
// text.
bool unproved(const Machine& m, const Owed& owed) {
  auto due = owed.size();
  while (due && owed[due - 1] == 0) --due;
  if (!due) return false;
  TextOffset first = kMaxDocument;
  std::size_t found = 0;
  for (NodeCount i = m.tape.records(); i != 0;) {
    const auto& node = m.tape.at(--i);
    if ((i & 1023) == 0) throwIfCancelled(m.stop);
    if (!real(m, node)) continue;
    first = std::min(first, node.begin);
    if (first + 1u < owed[found]) return true;
    if (++found == due) return false;
  }
  return true;
}

CURSIV_NOINLINE Exit run_splits(Machine& m, bool* retry,
                                FunctionRef<bool()> stops) {
  Exit exit = Exit::split;
  struct Choice {
    std::uint32_t arm;
    bool continuation, confirmed = false;
  };
  struct Site {
    std::size_t choice, keep, end;
    Token token;
    Indented indent;
    TextOffset at;
    std::uint32_t first, count, rereads;
    TextOffset sole;
    NodeCount from, limit = 0;
  };
  std::vector<Choice> choices;
  std::vector<Site> sites;
  std::vector<Frame> frames;
  Owed owed{};
  NodeCount records = 0;
  bool through = false;
  do {
    if (stops()) break;
    Prediction prediction;
    const bool advanced = sites.empty() || m.tape.records() != records;
    const auto next =
        arm(m, retry && (advanced || through) ? &prediction : nullptr,
            retry ? &owed : nullptr);
    const bool predicted = prediction.arm != kNoStack;
    through = prediction.through;
    if (predicted && advanced) {
      // At most the frame spanning the previous record boundary and its
      // suffix changed. Reuse the part that still matches the last snapshot.
      Frame* from = m.frames + m.standing(records);
      if (!sites.empty() &&
          static_cast<std::size_t>(from - m.frames) >= sites.back().keep) {
        const auto start = sites.size() == 1 ? 0 : sites[sites.size() - 2].end;
        const auto offset =
            static_cast<std::size_t>(from - m.frames) - sites.back().keep;
        if (offset < frames.size() - start)
          from = std::mismatch(
                     from, m.top, frames.begin() + start + offset, frames.end(),
                     [](Frame a, Frame b) { return a.state == b.state; })
                     .first;
      }
      frames.insert(frames.end(), from, m.top);
      sites.push_back({choices.size(),
                       static_cast<std::size_t>(from - m.frames), frames.size(),
                       m.tok, m.indented, static_cast<TextOffset>(m.at - m.src),
                       m.arms, m.armCount, m.rereads, prediction.soleEnd,
                       m.tape.records()});
      records = m.tape.records();
    }
    // Predictions before the same shift share one snapshot and must replay
    // together.
    if (!sites.empty())
      choices.push_back({next, predicted ? !advanced : m.planned > 1});
    if (next == kNoStack) {
      exit = Exit::refused;
      break;
    }
    m.resume = next;
    exit = m.t.drive(m);
    if (predicted && advanced) sites.back().limit = m.tape.records();
  } while (exit == Exit::split);
  if (!retry) return exit;
  *retry = false;
  if (exit == Exit::accepted) return exit;
  if (unproved(m, owed)) {
    *retry = true;
    return exit;
  }
  if (sites.empty()) return exit;

  // A failed reader expires after enough real shifts. If the next split
  // is already confirmed, reaching it past the sole token suffices.
  for (auto it = sites.rbegin(); it != sites.rend(); ++it) {
    const Site& s = *it;
    if (!s.sole) continue;
    throwIfCancelled(m.stop);
    unsigned need =
        s.choice + 1 < choices.size() && choices[s.choice + 1].confirmed
            ? 1
            : kValidateShifts;
    for (auto i = s.limit; i > s.from;) {
      const auto& node = m.tape.at(--i);
      if (node.end < s.sole) break;
      if ((i & 1023) == 0) throwIfCancelled(m.stop);
      if (real(m, node) && --need == 0) {
        choices[s.choice].confirmed = true;
        break;
      }
    }
  }

  // Confirm the elected actions against the recorded splits. An independent
  // full election between two predictions already certified its own plan.
  std::vector<Frame> stack;
  std::vector<std::uint32_t> plan;
  std::size_t next = 0, begin = 0;
  for (const Site& s : sites) {
    throwIfCancelled(m.stop);
    stack.resize(s.keep);
    stack.insert(stack.end(), frames.begin() + begin, frames.begin() + s.end);
    begin = s.end;
    if (s.choice < next) continue;
    if (choices[s.choice].confirmed) {
      next = s.choice + 1;
      continue;
    }
    plan.clear();
    resolve(m, stack, {}, m.src + s.at, s.token, s.indent, s.first, s.count,
            s.rereads, plan);
    next = s.choice;
    if (plan.empty() || plan.size() > choices.size() - next ||
        !std::equal(plan.begin(), plan.end(), choices.begin() + next,
                    [](auto a, Choice b) { return a == b.arm; })) {
      *retry = true;
      break;
    }
    next += plan.size();
    if (next < choices.size() && choices[next].continuation) {
      *retry = true;
      break;
    }
  }
  if (next == choices.size()) m.planned = m.plan.size();
  return exit;
}

}  // namespace

Exit run(Machine& m, bool* retry, FunctionRef<bool()> stops) {
  const Exit exit = m.t.drive(m);
  if (exit == Exit::split) [[unlikely]]
    return run_splits(m, retry, stops);
  if (retry) *retry = false;
  return exit;
}

}  // namespace cursiv::engine
