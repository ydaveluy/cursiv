#include "cursiv/engine/parser/Split.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <iterator>
#include <map>
#include <memory>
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

// A reading ahead, read on where it stands a token at a time: its explorer,
// which holds the split action it has not derived yet.
struct Ahead : Explorer {
  Ahead(Machine& text, Cactus& stacks, const Reading& from, Routes& routes)
      : Explorer(text, stacks, from, {.routes = &routes}) {}

  // Its last choice, or kNoStack to recover the plan from the graph.
  std::uint32_t path = kNoStack;
  // The text is read to its end; it took a token that is no indentation in
  // the round under way.
  bool done = false;
  bool stepped = false;
  // The step it takes first and the way it goes down, where a way down or a
  // split made it.
  Routes::Again again{};

  struct Trace {
    std::uint32_t node, arm, path;
  };
  Trace trace() const { return {node, arm, path}; }

  // Takes a token, its step begun as a reading just made begins it.
  Exit take() {
    fresh = left = kids = 0;
    solid = false;
    events = 0;
    const Exit exit = step_down(*this, again);
    again.step = nullptr;
    again.pin = kNoStack;
    return exit;
  }
};

}  // namespace

bool Explorer::visited(std::uint32_t production, const char* p, Token held) const {
  const auto closure = options.closure;
  return !closure->seen.insert({node, fresh, production,
      closure->guards ? *closure->guards : 0, static_cast<TextOffset>(p - text.src),
      held.end ? static_cast<TextOffset>(held.end - text.src) : kNoStack, held.head,
      closure->context, indented}).second;
}

namespace {

std::uint64_t join_hash(std::uint32_t state, std::uint32_t parent, TextOffset end,
                        std::uint64_t held, TextOffset heldEnd) {
  std::uint64_t key = (std::uint64_t{parent} << 32 | state) * 0x9E3779B97F4A7C15ull;
  key ^= held ^ (std::uint64_t{end} << 32 | heldEnd);
  return std::rotl(key * 0xC2B2AE3D27D4EB4Full, 32);
}

}  // namespace

std::uint32_t Cactus::place_of(const Node& n) {
  std::uint32_t key = n.state ^ n.heldEnd << 9 ^ static_cast<std::uint32_t>(n.held) << 4 ^
                      n.second << 18 ^ n.tag >> kTagBits ^ n.indent.level << 13 ^ n.indent.bracket;
  if ((n.tag & kPlain) != 0) key ^= n.parent * 0x85EBCA6Bu;
  key *= 0x9E3779B9u;
  return key ^ key >> 15;
}

std::uint32_t Cactus::place_with(std::uint32_t first, std::uint32_t parent) {
  const std::uint32_t key = (first ^ parent << 11 ^ parent >> 7) * 0x9E3779B9u;
  return key ^ key >> 15;
}

void Cactus::grow(bool front, std::size_t size) {
  auto& slots = front ? _front : _slots;
  // The new table is made first: a failed allocation keeps the old one.
  slots = std::vector<std::uint32_t>(size, 0u);
  const std::uint32_t base = front ? _frontBase : _slotBase;
  const std::size_t mask = slots.size() - 1;
  const auto keep = [&](std::uint32_t index) {
    const Node& n = _nodes[index];
    std::size_t slot = ((n.tag & kWith) != 0 ? place_with(n.last, n.parent) : place_of(n)) & mask;
    while (slots[slot] != 0) slot = (slot + 1) & mask;
    slots[slot] = base + index;
  };
  const auto count = static_cast<std::uint32_t>(_nodes.size());
  if (!front) {
    for (std::uint32_t index = 0; index < count; ++index)
      if ((_nodes[index].tag & kPlain) != 0) keep(index);
    return;
  }
  for (const std::uint32_t node : _waited) keep(node - _base);
  for (std::uint32_t index = _fresh - _base; index < count; ++index)
    if ((_nodes[index].tag & kPlain) == 0) keep(index);
}

void Cactus::wait(std::uint32_t node) {
  if (node < _base) return;
  const auto count = static_cast<std::uint32_t>(_nodes.size());
  const auto slot_of = [&](std::uint32_t at) -> std::uint32_t& {
    const Node& n = _nodes[at - _base];
    const auto mask = _front.size() - 1;
    auto slot = ((n.tag & kWith) != 0 ? place_with(n.last, n.parent) : place_of(n)) & mask;
    while (_front[slot] - _frontBase < count && _front[slot] - _frontBase != at - _base)
      slot = (slot + 1) & mask;
    return _front[slot];
  };
  // An indexed node includes its entire suffix. Publish the new prefix together.
  const auto first = _waited.size();
  try {
    for (auto at = node; at != kNoStack && slot_of(at) - _frontBase >= count; at = _nodes[at - _base].next)
      _waited.push_back(at);
    const auto needed = 2 * (_waited.size() + count - (_fresh - _base));
    if (first != _waited.size() && needed > _front.size()) {
      grow(true, std::bit_ceil(needed));
      return;
    }
  } catch (...) {
    _waited.resize(first);
    throw;
  }
  for (auto i = first; i < _waited.size(); ++i) slot_of(_waited[i]) = _frontBase + (_waited[i] - _base);
}

std::uint32_t Cactus::intern_node(std::uint32_t state, std::uint32_t parent, std::uint32_t depth,
                                  std::uint64_t held) {
  const auto count = static_cast<std::uint32_t>(_nodes.size());
  const Node sought{state, depth, held, kNoHeldEnd, parent, kPlain};
  const auto same = [&](const Node& n) {
    return (n.tag & kPlain) != 0 && n.state == state && n.parent == parent && n.second == depth &&
           n.held == held;
  };
  // A parent's first child is often made right after it; the last node has none.
  const std::uint32_t child = parent + 1 - _base;
  if (child < count && same(_nodes[child])) return parent + 1;
  const std::uint32_t place = place_of(sought);
  std::size_t mask = _slots.size() - 1;
  std::size_t slot = place & mask;
  for (std::uint32_t at; (at = _slots[slot] - _slotBase) < count; slot = (slot + 1) & mask)
    if (child != count && same(_nodes[at])) return _base + at;
  if (2 * (std::size_t{_kept} + 1) > _slots.size()) {
    grow(false, 2 * _slots.size());
    mask = _slots.size() - 1;
    for (slot = place & mask; _slots[slot] - _slotBase < count; slot = (slot + 1) & mask) {}
  }
  _nodes.push_back(sought);
  _slots[slot] = _slotBase + count;
  ++_kept;
  return _base + count;
}

Cactus::Pushed Cactus::push(std::uint32_t state, std::uint32_t parent, Place place,
                           std::uint64_t heldHead, TextOffset heldEnd, Derivation made,
                           std::size_t childCount) {
  const Node sought{state, place.end, heldHead, heldEnd, parent, place.invented << kTagBits,
                    kNoStack, kNoStack, kNoStack, place.indent};
  const auto count = static_cast<std::uint32_t>(_nodes.size());
  std::size_t mask = _front.size() - 1;
  std::uint32_t hash = place_of(sought);
  std::size_t slot = hash & mask;
  std::uint32_t first = kNoStack;
  for (std::uint32_t at; (at = _front[slot] - _frontBase) < count; slot = (slot + 1) & mask) {
    const Node& n = _nodes[at];
    if ((n.tag & kWith) == 0 && n.state == sought.state && n.second == sought.second &&
        n.held == sought.held && n.heldEnd == sought.heldEnd &&
        n.tag >> kTagBits == sought.tag >> kTagBits && n.indent == sought.indent) {
      first = at;
      break;
    }
  }
  if (first != kNoStack) {
    if (_nodes[first].parent == sought.parent) return add_way(_base + first, made, childCount);
    // The nodes that stand with the first are found by their parents.
    hash = place_with(_base + first, sought.parent);
    slot = hash & mask;
    for (std::uint32_t at; (at = _front[slot] - _frontBase) < count; slot = (slot + 1) & mask) {
      const Node& n = _nodes[at];
      if ((n.tag & kWith) != 0 && n.last == _base + first && n.parent == sought.parent)
        return add_way(_base + at, made, childCount);
    }
  }
  if (2 * (std::size_t{count - (_fresh - _base)} + _waited.size() + 1) > _front.size()) {
    grow(true, 2 * _front.size());
    mask = _front.size() - 1;
    for (slot = hash & mask; _front[slot] - _frontBase < count; slot = (slot + 1) & mask) {}
  }
  Node& node = _nodes.emplace_back(sought);
  const auto way = _ways.size();
  try {
    if (made.production != kNoProduction || made.arm != kNoStack) {
      made.next = kNoStack;
      _ways.push_back(made);
      node.first = static_cast<std::uint32_t>(way);
    } else {
      node.first = 0;
    }
    if (first != kNoStack && (_nodes[first].tag & kPassed) != 0)
      _late.push_back({_base + first, _base + count});
  } catch (...) {
    _ways.resize(way);
    _nodes.pop_back();
    throw;
  }
  _front[slot] = _frontBase + count;
  if (first == kNoStack) return {_base + count, false};
  // It stands with the first: what readings went down the first for is read
  // again down it.
  Node& head = _nodes[first];
  _nodes[head.last == kNoStack ? first : head.last - _base].next = _base + count;
  head.last = _base + count;
  head.tag |= kStands;
  if ((_joined += 2) == (1u << 31)) [[unlikely]] {
    std::ranges::fill(_forks, 0u);
    _joined = 2;
  }
  node.tag |= kWith;
  node.last = _base + first;
  return {_base + count, true};
}

void Cactus::grow_alternatives() {
  _entrySlots = std::vector<std::uint32_t>(2 * _entrySlots.size(), kNoStack);
  _entryBase = 0;
  const auto mask = _entrySlots.size() - 1;
  for (std::uint32_t i = 0; i < _entries.size(); ++i) {
    const auto& entry = _entries[i];
    if (entry.way < _alternatives[entry.node - _base].floor) continue;
    auto slot = entry.hash & mask;
    while (_entrySlots[slot] != kNoStack) slot = (slot + 1) & mask;
    _entrySlots[slot] = i;
  }
}

Cactus::Pushed Cactus::add_way(std::uint32_t node, Derivation made, std::size_t count) {
  const Pushed pushed{node, true};
  auto& head = _nodes[node - _base].first;
  const auto children = kids(made, count);
  const auto same = [&](std::uint32_t at) {
    return _ways[at].production == made.production &&
           std::ranges::equal(children, kids(_ways[at], count));
  };
  const auto reuse = [&] {
    _kids.resize(_kids.size() - count);
    return pushed;
  };
  if (same(head)) return reuse();
  if (_alternatives.size() < _nodes.size()) _alternatives.resize(_nodes.size());
  auto& ways = _alternatives[node - _base];
  if (ways.first == kNoStack) ways.first = head;
  if (ways.first != head && same(ways.first)) return reuse();
  std::uint64_t key = (std::uint64_t{node} << 32) | made.production;
  key *= 0xC2B2AE3D27D4EB4Full;
  for (const auto child : children) key = (key ^ child) * 0x9E3779B97F4A7C15ull;
  key = std::rotl(key, 32) * 0xC2B2AE3D27D4EB4Full;
  for (;;) {
    const auto mask = _entrySlots.size() - 1;
    auto slot = key & mask;
    std::size_t vacant = _entrySlots.size();
    for (std::uint32_t at; (at = _entrySlots[slot] - _entryBase) < _entries.size();) {
      const auto& entry = _entries[at];
      if (entry.way < _alternatives[entry.node - _base].floor) {
        if (vacant == _entrySlots.size()) vacant = slot;
      } else if (entry.hash == key && entry.node == node && same(entry.way)) {
        return reuse();
      }
      slot = (slot + 1) & mask;
    }
    if (_entries.size() > mask / 2) {
      grow_alternatives();
      continue;
    }
    if (vacant == _entrySlots.size()) vacant = slot;
    const auto id = static_cast<std::uint32_t>(_entries.size());
    _entries.push_back({key, node, static_cast<std::uint32_t>(_ways.size())});
    made.next = head;
    try {
      _ways.push_back(made);
    } catch (...) {
      _entries.pop_back();
      throw;
    }
    head = _entries.back().way;
    _entrySlots[vacant] = _entryBase + id;
    ++_revision;
    return pushed;
  }
}

Cactus::Pushed Cactus::push_group(std::uint32_t state, std::uint32_t parent, Place place,
                                  std::uint64_t heldHead, TextOffset heldEnd, Derivation made,
                                  std::size_t count, Routes& routes) {
  if (_group.empty()) return push(state, parent, place, heldHead, heldEnd, made, count);
  // The first push may discard its children. Keep only the prefix shared by the group.
  const auto prefix = kids(made, count - _groupRest - 1);
  _groupKids.assign(prefix.begin(), prefix.end());
  const auto under = this->state(parent);
  const Pushed all = push(state, parent, place, heldHead, heldEnd, made, count);
  for (const Member& member : _group) {
    if (this->state(member.under) != under) {
      routes.forks.push_back(routes.pin(member.node, first_of(member.node), kNoStack));
      continue;
    }
    made.kids = static_cast<std::uint32_t>(_kids.size());
    _kids.insert(_kids.end(), _groupKids.begin(), _groupKids.end());
    auto node = member.node;
    _kids.push_back(node);
    for (auto left = _groupRest; left != 0; --left) {
      node = this->parent(node);
      if (node >= _base) _nodes[node - _base].tag |= kPassed;
      _kids.push_back(node);
    }
    push(state, member.under, place, heldHead, heldEnd, made, count);
  }
  _group.clear();
  return all;
}

void Cactus::append_reverse(std::vector<std::uint32_t>& out, std::uint32_t choice, bool pending) const {
  while (choice != kNoStack) {
    const Choice& c = _choices[choice];
    out.push_back(c.arm);
    choice = pending ? c.pending : c.path;
  }
}

void Cactus::noted(std::uint32_t top, std::uint32_t node, std::uint32_t depth, bool own) {
  if (node - _fresh >= _seenOf.size()) _seenOf.resize(_nodes.size() + _base - _fresh, 0u);
  auto& last = _seenOf[node - _fresh];
  const auto links = own ? std::span<const std::uint32_t>{} : std::span<const std::uint32_t>(_kids).last(depth);
  const auto path = [&](const Seen& seen) {
    return seen.links == kNoStack ? std::span<const std::uint32_t>{}
                                  : std::span<const std::uint32_t>(_seenLinks).subspan(seen.links, seen.depth);
  };
  auto indexed = _walkIndex.end();
  if (last != 0) {
    const auto same = [&](const Seen& seen) {
      return seen.top == top && seen.depth == depth && std::ranges::equal(links, path(seen));
    };
    const Seen& before = _seen[last - 1];
    if (same(before)) return;
    // The latest walk is checked directly. Only its predecessors need the index.
    const auto key = [node](std::uint32_t top, std::span<const std::uint32_t> path) {
      for (auto child : path) top = (top ^ child) * 16777619u;
      return (std::uint64_t{node} << 32) | top;
    };
    if (before.next != 0) {
      const auto [first, end] = _walkIndex.equal_range(key(top, links));
      for (auto it = first; it != end; ++it)
        if (same(_seen[it->second])) return;
    }
    indexed = _walkIndex.emplace(key(before.top, path(before)), last - 1);
  }
  const auto start = _seenLinks.size();
  try {
    _seenLinks.insert(_seenLinks.end(), links.begin(), links.end());
    _seen.push_back({top, own ? kNoStack : static_cast<std::uint32_t>(start), depth, last});
  } catch (...) {
    _seenLinks.resize(start);
    if (last != 0) _walkIndex.erase(indexed);
    throw;
  }
  last = static_cast<std::uint32_t>(_seen.size());
}

std::uint32_t Cactus::descend(std::uint32_t top, std::uint32_t node, std::uint32_t count,
                              std::uint32_t done, Routes& routes, bool keep, bool inspect) {
  if (inspect) routes.inspected = true;
  routes.top = top;
  const std::size_t kept = _kids.size();
  std::uint32_t used = 0;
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
        if (node >= _fresh && node != top && used == routes.path.size()) noted(top, node, done, own);
        n.tag |= kPassed;
      }
      if (used < routes.path.size() && routes.pins[routes.path[used]].first == node) {
        taken = routes.pins[routes.path[used++]].node;
      } else if ((n.tag & kStands) != 0 && used == routes.path.size()) {
        // A reduction takes along the other ways down of one node only.
        for (const Member& member : _group)
          routes.forks.push_back(routes.pin(member.node, first_of(member.node), kNoStack));
        _group.clear();
        const std::uint32_t rest = count - 1;
        const bool takes = keep && routes.path.empty() && !routes.inspected;
        for (std::uint32_t at = n.next; at != kNoStack; at = _nodes[at - _base].next) {
          std::uint32_t under = _nodes[at - _base].parent;
          bool plain = takes;
          for (std::uint32_t left = rest; plain && left != 0; --left) {
            plain = under < _fresh && (under < _base || (_nodes[under - _base].tag & kStands) == 0);
            under = parent(under);
          }
          if (plain) _group.push_back({at, under});
          else routes.forks.push_back(routes.pin(at, node, routes.last()));
        }
        _groupRest = rest;
        routes.path.push_back(routes.pin(node, node, routes.last()));
        ++used;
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
  _forks.resize(_nodes.size());
  auto at = node;
  bool found = false;
  for (; at != kNoStack && at >= _base; at = parent(at)) {
    const auto known = _forks[at - _base];
    if (known >= _joined) {
      found = (known & 1) != 0;
      break;
    }
    if ((_nodes[at - _base].tag & kStands) != 0) {
      found = true;
      break;
    }
  }
  while (node != at) {
    _forks[node - _base] = _joined | found;
    node = parent(node);
  }
  return found;
}

[[gnu::flatten]] void Explorer::push(std::uint32_t state, std::uint32_t production, Token held) {
  if (options.routes && options.keepShift) [[likely]] {
    node = made(state, held, production);
  } else {
    node = options.keepShift ? stacks.intern(state, node) : stacks.probe(state, node);
    if (options.routes && stacks.parts()) {
      options.routes->arm = arm;
      events = kParted;
    }
  }
  fresh = solid ? 0 : fresh + 1;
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
  return (events & kMet) != 0 ? Exit::joined : Exit::shifted;
}

std::uint32_t Explorer::made(std::uint32_t state, Token held, std::uint32_t production) {
  const TextOffset heldEnd = held.end == nullptr
                                 ? Cactus::kNoHeldEnd
                                 : static_cast<TextOffset>(held.end - text.src);
  const Derivation way{.production = production, .kids = kids, .arm = arm};
  const Cactus::Place place{read(), invented, indented};
  Cactus::Pushed pushed;
  if (stacks.parts()) [[unlikely]] {
    options.routes->arm = arm;
    pushed = stacks.push_group(state, node, place, held.head, heldEnd, way, left, *options.routes);
    events = static_cast<std::uint8_t>(kParted | (pushed.met ? kMet : 0));
  } else {
    pushed = stacks.push(state, node, place, held.head, heldEnd, way, left);
    events = pushed.met ? kMet : 0;
  }
  arm = kNoStack;
  return pushed.node;
}

bool Explorer::parted(State<Explorer>* again, const char* p, NodeCount cell, const char* tokenEnd,
                      std::uint64_t tokenHead) {
  Routes& routes = *options.routes;
  // A reduction that made its node took its split action with it.
  const std::uint32_t pending = (events & kParted) != 0 ? routes.arm : arm;
  for (const std::uint32_t pin : routes.forks)
    routes.entries.push_back({{routes.top, resume, at, {tokenEnd, tokenHead}, indented}, pending,
                              invented, {again, cell, p, pin}});
  routes.forks.clear();
  routes.path.clear();
  routes.inspected = false;
  stacks.pinned(false);
  // A node gained another to stand with after readings went down it: each
  // reads on again from where it left, down the way it took then the node
  // gained.
  for (const Cactus::Late& late : stacks.grown()) {
    const auto reread = [&](std::uint32_t from, std::span<const std::uint32_t> taken) {
      std::uint32_t pin = kNoStack;
      for (const std::uint32_t node : taken) pin = routes.pin(node, stacks.first_of(node), pin);
      pin = routes.pin(late.node, late.first, pin);
      const Cactus::Stand stand = stacks.stand(from);
      const bool holds = stand.heldEnd != Cactus::kNoHeldEnd;
      routes.entries.push_back(
          {{from, 2 * stand.state + holds, text.src + stand.at,
            holds ? Token{text.src + stand.heldEnd, stand.held} : Token{nullptr, 0}, stand.indent},
           kNoStack, stand.invented, {nullptr, 0, nullptr, pin}});
    };
    reread(late.first, {});
    stacks.walks(late.first, reread);
  }
  stacks.settled();
  const bool met = (events & kMet) != 0;
  events = 0;
  return met;
}

namespace {

// The readings one reading forks into as it takes its token, by their places,
// the one opened last read first. A fallback is read until it leaves its
// split or returns to the same stack and token without advancing.
struct Forks {
  static constexpr std::uint32_t kLeave = ~std::uint32_t{0};
  std::vector<std::uint32_t> open;

  void clear() {
    open.clear();
    _active.clear();
    _entered.clear();
  }
  // Whether the fallback of the split `r` stands at, of actions from `first`,
  // is not read already: it is left once what opens after it is read.
  bool enter(const Reading& r, std::uint32_t first) {
    const auto [site, fresh] = _active.insert(r.site(first));
    if (!fresh) return false;
    _entered.push_back(site);
    open.push_back(kLeave);
    return true;
  }
  bool pending() {
    for (; !open.empty() && open.back() == kLeave; open.pop_back()) {
      _active.erase(_entered.back());
      _entered.pop_back();
    }
    return !open.empty();
  }

 private:
  std::set<SplitSite> _active;
  std::vector<std::set<SplitSite>::iterator> _entered;
};

// A derivation and the level reached in its unit chain. An original frame has no way.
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
// tokens from one place, the lexer's choice at the first tells; else the decisions
// of two ways are compared as a reading from the top down meets them, and the
// first that differs tells.
class Election {
 public:
  Election(const Machine& text, Cactus& stacks)
      : t(text.t), text(text), stacks(stacks), stop(text.stop) {}

  // Forgets what was elected. The frames end where the readings begin, at `origin`.
  void clear(TextOffset origin) {
    _origin = origin;
    _need = kNoStack;
    _open.clear();
    _folds.clear();
    if (!_verdicts.empty()) _verdicts = decltype(_verdicts){};
    _apart.clear();
  }

  // The lexer's choice between the readings on `a` and `b`: -1 for `a`, 1 for
  // `b` at the first place their texts since they parted read different
  // tokens; 0 where none tells.
  int lexical(std::uint32_t a, std::uint32_t b) {
    if (_apart.empty()) return 0;
    std::uint32_t x = a, y = b;
    while (x != y) {
      if (x > y) x = stacks.parent(x);
      else y = stacks.parent(y);
    }
    const auto end = [&](std::uint32_t n) { return n >= stacks.base() ? stacks.end(n) : 0; };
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

  // Readings took different tokens from `place`, counted as the ends of nodes
  // are: elections over text that holds it compare tokens first.
  void readApart(TextOffset place) {
    const auto at = std::ranges::lower_bound(_apart, place);
    if (at == _apart.end() || *at != place) _apart.insert(at, place);
  }

  // The split actions in reading order. A merged reading takes its choices from the elected ways.
  void plan(const Ahead::Trace& trace, std::vector<std::uint32_t>& out) {
    const auto begin = out.size();
    if (trace.path != kNoStack && stacks.revision() == 0) {
      stacks.append_reverse(out, trace.path, false);
    } else {
      stacks.append_reverse(out, trace.arm, true);
      for (auto top = trace.node; top != kNoStack && top >= stacks.base(); top = stacks.parent(top)) {
        std::span<const std::uint32_t> nodes(&top, 1);
        for (;;) {
          while (!nodes.empty()) {
            throwIfCancelled(stop);
            const auto node = nodes.front();
            nodes = nodes.subspan(1);
            if (node < stacks.base() || stacks.ways(node) == 0) continue;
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
    struct Open { std::uint32_t node, from, kids; };
    std::vector<Node> nodes;
    std::vector<Open> open;
    std::vector<std::uint32_t> spine, listed;
  };

  // How many of the first actions of `plan` the reading of `trace` took too,
  // as `plan(trace)` lists them, up to the first that differs or to its last.
  // `found` serves one plan, which may only shorten between two calls.
  [[gnu::cold]] CURSIV_NOINLINE std::size_t shared(const Ahead::Trace& trace,
                                                   std::span<const std::uint32_t> plan,
                                                   Compared& found) {
    if (trace.path != kNoStack && stacks.revision() == 0)
      return along(trace.path, false, 0, plan, found).first;
    std::uint32_t node = trace.node;
    for (; node != kNoStack && node >= stacks.base() && !compared(found, node).stackKnown;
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
      if (a == kNoStack || b == kNoStack || a < stacks.base() || b < stacks.base() ||
          stacks.state(a) != stacks.state(b)) return false;
    }
    _remaining.push_back({{a}, {b}, false, over});
    for (;;) {
      const int rank = order(0);
      if (_need == kNoStack) return rank < 0;
      elected(_need);
    }
  }

 private:
  const Derivation& selected(std::uint32_t node) {
    const auto first = stacks.ways(node);
    return stacks.way(stacks.way(first).next == kNoStack ? first : elected(node));
  }
  [[nodiscard]] Compared::Node& compared(Compared& found, std::uint32_t node) const {
    const std::size_t at = node - stacks.base();
    if (at >= found.nodes.size()) found.nodes.resize(at + 1);
    return found.nodes[at];
  }
  // Where the actions of `root`, listed as `plan` lists them, stop matching
  // `plan` read from `from`, and whether all of them match. Each node is
  // compared once from one place; past the end of `plan` none is.
  std::pair<std::uint32_t, bool> matched(std::uint32_t root, std::uint32_t from,
                                         std::span<const std::uint32_t> plan, Compared& found) {
    if (const Compared::Node& known = compared(found, root); known.known && known.from == from)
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
      for (auto& done = found.open.back().kids; whole && at < end && done < children.size();) {
        const auto kid = children[children.size() - ++done];
        if (kid < stacks.base() || stacks.ways(kid) == 0) continue;
        if (const auto& known = compared(found, kid); known.known && known.from == at) {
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
  std::pair<std::uint32_t, bool> along(std::uint32_t choice, bool pending, std::uint32_t at,
                                       std::span<const std::uint32_t> plan, Compared& found) const {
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
    const auto wait = [&](std::uint32_t node) {
      const auto best = stacks.ways(node);
      _waiting.push_back({node, best, stacks.way(best).next, _remaining.size(), _x.size(), _y.size()});
    };
    _waiting.clear();
    wait(root);
    while (!_waiting.empty()) {
      throwIfCancelled(stop);
      auto& [node, best, other, base, x, y] = _waiting.back();
      if (other == kNoStack) {
        stacks.settle(node, best);
        _waiting.pop_back();
        continue;
      }
      if (_remaining.size() == base) {
        if (const TextOffset last = apart(stacks.parent(node), stacks.end(node)); last != kNoPlace) {
          // A walk left for the election of a node goes on where it stopped.
          if (_x.size() == x && _y.size() == y) {
            std::ranges::copy(kids(stacks.way(other)), std::back_inserter(_x));
            std::ranges::copy(kids(stacks.way(best)), std::back_inserter(_y));
          }
          const int lex = tokens(x, y, last);
          if (_need != kNoStack) {
            wait(_need);
            continue;
          }
          _x.resize(x);
          _y.resize(y);
          if (lex != 0) {
            if (lex < 0) best = other;
            other = stacks.way(other).next;
            continue;
          }
        }
        _remaining.push_back({cursor(node, other), cursor(node, best)});
      }
      const int rank = order(base);
      if (_need != kNoStack) {
        wait(_need);
        continue;
      }
      if (rank < 0) best = other;
      other = stacks.way(other).next;
    }
    _need = kNoStack;
    return stacks.ways(root);
  }

  // The last place readings took different tokens from within the text read
  // over `parent` up to `end`; kNoPlace for none.
  [[nodiscard]] TextOffset apart(std::uint32_t parent, TextOffset end) const {
    const TextOffset begin = parent >= stacks.base() && parent != kNoStack ? stacks.end(parent) : 0;
    const auto past = std::ranges::lower_bound(_apart, end);
    return past == _apart.begin() || past[-1] < begin ? kNoPlace : past[-1];
  }
  std::span<const std::uint32_t> kids(const Derivation& way) const {
    return way.production == kNoProduction ? std::span<const std::uint32_t>{}
                                           : stacks.kids(way, t.productionSize[way.production]);
  }
  // Whether a node is a frame or a shifted token.
  [[nodiscard]] bool leaf(std::uint32_t node) const {
    return node < stacks.base() || stacks.way(stacks.ways(node)).production == kNoProduction;
  }
  // The token a leaf shifted; none for a frame or a token of no text.
  [[nodiscard]] Token shifted(std::uint32_t node) const {
    if (node < stacks.base()) return {};
    const auto [state, end, held, heldEnd] = stacks.key(node);
    const Token token{text.src + heldEnd, held};
    return token.end == text.src + token.begin(text) ? Token{} : token;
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
      const Token u = leafA ? shifted(a) : Token{}, v = leafB ? shifted(b) : Token{};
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
          return stacks.end(n) - static_cast<TextOffset>(w.end - text.src - w.begin(text)) > last;
        };
        if (u.begin(text) != v.begin(text) || (past(a, u) && past(b, v))) return 0;
        if (u.end != v.end) return u.end > v.end ? -1 : 1;
        const auto rankU = text.rank(u), rankV = text.rank(v);
        if (rankU != rankV) return rankU < rankV ? -1 : 1;
        _x.pop_back();
        _y.pop_back();
        continue;
      }
      // Open the node that holds more text, else the one made later: it may hold the other.
      const bool openA =
          !leafA && (leafB || stacks.end(a) > stacks.end(b) || (stacks.end(a) == stacks.end(b) && a > b));
      auto& side = openA ? _x : _y;
      const std::uint32_t way = stacks.ways(side.back());
      if (stacks.way(way).next != kNoStack) {
        _need = side.back();
        return 0;
      }
      side.pop_back();
      std::ranges::copy(kids(stacks.way(way)), std::back_inserter(side));
    }
  }

  // The elected way of `node`, from its outermost production. A node with
  // several ways still is asked for.
  Cursor cursor(std::uint32_t node, std::uint32_t way = kNoStack) {
    if (way == kNoStack) {
      way = stacks.ways(node);
      if (way != kNoStack && stacks.way(way).next != kNoStack) _need = node;
    }
    if (way != kNoStack) return {node, way, 0, stacks.hops(t, node, stacks.way(way))};
    const std::uint32_t made = sole(node);
    const std::uint32_t under = made == kNoProduction ? kNoStack : stacks.parent(node);
    return {node, way, 0, under == kNoStack ? 0 : t.derivation(stacks.state(under), made, 0)};
  }
  // The one production that made a frame, where its state tells it.
  [[nodiscard]] std::uint32_t sole(std::uint32_t node) const {
    return t.soleOf != nullptr && node != kNoStack && node < stacks.base() ? t.soleOf[stacks.state(node)]
                                                                         : kNoProduction;
  }
  [[nodiscard]] std::uint32_t production(const Cursor& c) const {
    if (c.unit(t)) return t.unitProduction(c.list, c.level);
    return c.way == kNoStack ? sole(c.node) : stacks.way(c.way).production;
  }
  // Where the text of a node ends: a frame's is read before the readings begin.
  [[nodiscard]] TextOffset end_of(std::uint32_t node) const {
    return node != kNoStack && node >= stacks.base() ? stacks.end(node) : _origin;
  }
  // The left operand of the turn `c` stands on; none where `c` is a frame or
  // the base of its fold, as a turn that reads a prefix is.
  Cursor lead(const Cursor& c) {
    if (c.way == kNoStack) return {};
    const std::uint32_t p = production(c);
    if (p == kNoProduction || (t.productionOrder[p] & 5) != 1) return {};
    return first(c, p);
  }
  // The first child of `c`, which `p` made.
  Cursor first(const Cursor& c, std::uint32_t p) {
    throwIfCancelled(stop);
    if (c.unit(t)) return c.inner();
    return cursor(stacks.kids(stacks.way(c.way), t.productionSize[p]).back());
  }
  // The fold of a node's one way: how many productions it holds, 0 while it
  // is not counted, and the node and level of its base.
  struct Fold {
    std::uint32_t revision = 0;
    std::uint32_t count = 0;
    std::uint32_t base = kNoStack;
    std::uint32_t level = 0;
  };
  Fold& fold(std::uint32_t node) {
    const std::size_t at = node - stacks.base();
    if (at >= _folds.size()) _folds.resize(at + 1);
    Fold& known = _folds[at];
    if (known.revision != stacks.revision()) known = {stacks.revision(), 0, kNoStack, 0};
    return known;
  }
  // How many productions the fold of `c` holds, its base counted, and its
  // base. A list is counted from the list it goes on, which was counted before.
  std::pair<std::size_t, Cursor> turns(Cursor c) {
    std::size_t count = 0;
    Cursor base{};
    _counted.clear();
    for (; c.node != kNoStack && _need == kNoStack; c = lead(c)) {
      base = c;
      if (c.level == 0 && c.node >= stacks.base() && stacks.way(c.way).next == kNoStack &&
          stacks.ways(c.node) == c.way) {
        if (const Fold known = fold(c.node); known.count != 0) {
          count += known.count;
          base = cursor(known.base);
          base.level = known.level;
          break;
        }
        _counted.emplace_back(c.node, count);
      }
      ++count;
    }
    if (_need == kNoStack)
      for (const auto& [node, before] : _counted) {
        throwIfCancelled(stop);
        fold(node) = {stacks.revision(), static_cast<std::uint32_t>(count - before), base.node, base.level};
      }
    return {count, base};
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
    if (mine != turn) return t.productionOrder[mine] < t.productionOrder[turn] ? 1 : -1;
    const std::uint32_t via = t.turnVia[over];
    const std::size_t size = t.productionSize[mine];
    if (via == kNoProduction || size < 2) return 0;
    const Cursor second = cursor(stacks.kids(stacks.way(past.way), size)[size - 2]);
    if (_need != kNoStack || second.way == kNoStack) return 0;
    const std::uint32_t read = production(second);
    if (read == kNoProduction || read == via || (t.productionOrder[read] & 3) != 0) return 0;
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
      _remaining.pop_back();
      const auto pending = _remaining.size();
      int rank = item.rank;
      if (rank == 0) {
        const auto x = item.left.way == kNoStack ? cursor(item.left.node) : item.left;
        const auto y = item.right.way == kNoStack ? cursor(item.right.node) : item.right;
        rank = _need == kNoStack ? compare(x, y, item.over, item.turn) : 0;
        if (_need != kNoStack) {
          while (!_judging.empty() && _judging.back().at >= pending) _judging.pop_back();
          _remaining.resize(pending);
          _remaining.push_back(item);
          return 0;
        }
      }
      if (rank != 0) {
        // The rank is that of every pair of folds whose bases were being compared.
        for (; !_judging.empty() && _judging.back().at >= base; _judging.pop_back())
          _verdicts.try_emplace(_judging.back().folds, rank);
        _remaining.resize(base);
        return rank;
      }
    }
    return 0;
  }

  int compare(Cursor x, Cursor y, std::uint32_t over, bool folded) {
    for (;;) {
      // A frame is known by the one production that makes its symbol, if any.
      const std::uint32_t px = x.node == kNoStack ? kNoProduction : production(x);
      const std::uint32_t py = y.node == kNoStack ? kNoProduction : production(y);
      const bool frame = (x.way == kNoStack && px == kNoProduction) ||
                         (y.way == kNoStack && py == kNoProduction);
      if (!folded && (frame || (px != kNoProduction && (t.productionOrder[px] & 3) != 0))) {
        // A left recursion reads as its fold, told apart from the base on:
        // one that goes on where the other stops is preferred. Of two folds
        // that end apart, the bases compare first; where they tie, the one
        // that ends further goes on.
        const TextOffset endX = end_of(x.node), endY = end_of(y.node);
        if (over == kNoStack && !frame && endX != endY &&
            ((t.productionOrder[px] | (py == kNoProduction ? 0 : t.productionOrder[py])) & 2) != 0) {
          if (!_verdicts.empty())
            if (const auto known = _verdicts.find({x, y}); known != _verdicts.end())
              return known->second;
          const Cursor baseX = turns(x).second;
          const Cursor baseY = turns(y).second;
          if (_need != kNoStack) return 0;
          const int further = endX > endY ? -1 : 1;
          if (baseX == baseY) return further;
          _judging.push_back({_remaining.size(), {x, y}});
          _remaining.push_back({{}, {}, false, kNoStack, further});
          x = baseX;
          y = baseY;
        } else {
          const std::size_t countX = turns(x).first;
          const std::size_t countY = turns(y).first;
          if (_need != kNoStack) return 0;
          Cursor past{};
          for (std::size_t i = countY; i < countX; ++i) past = std::exchange(x, lead(x));
          for (std::size_t i = countX; i < countY; ++i) past = std::exchange(y, lead(y));
          if (x == y && countX == countY) return 0;
          if (x == y)
            return (countX > countY ? -1 : 1) *
                   (over == kNoStack ? 1 : ahead(past, over));
          for (Cursor a = lead(x), b = lead(y); !(a == b); a = lead(x), b = lead(y)) {
            _remaining.push_back({x, y, true});
            x = a;
            y = b;
          }
        }
        // Bases that read their prefixes compare those afresh, then the rest.
        if (const std::uint32_t rx = production(x), ry = production(y);
            x.way != kNoStack && y.way != kNoStack && rx != kNoProduction && ry != kNoProduction &&
            (t.productionOrder[rx] & t.productionOrder[ry] & 4) != 0) {
          _remaining.push_back({x, y, true});
          x = first(x, rx);
          y = first(y, ry);
          if (_need != kNoStack) return 0;
          over = kNoStack;
          continue;
        }
        folded = true;
        continue;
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
      if ((x.way == kNoStack && !unitX) || (y.way == kNoStack && !unitY)) return 0;
      if (!unitX && !unitY) {
        // Compare the leftmost child first.
        const auto size = t.productionSize[px];
        const auto kx = stacks.kids(stacks.way(x.way), size), ky = stacks.kids(stacks.way(y.way), size);
        for (std::size_t i = 0; i < size - skipFirst; ++i)
          if (kx[i] != ky[i]) _remaining.push_back({{kx[i]}, {ky[i]}});
        return 0;
      }
      if (skipFirst) return 0;
      x = unitX ? x.inner() : Cursor{stacks.kids(stacks.way(x.way), 1).front()};
      y = unitY ? y.inner() : Cursor{stacks.kids(stacks.way(y.way), 1).front()};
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
  // A suspended election keeps its comparisons and token walks above these offsets.
  std::uint32_t _need = kNoStack;
  struct Ballot { std::uint32_t node, best, other; std::size_t base, x, y; };
  std::vector<Ballot> _waiting;
  // Unread siblings in the elected forest. Its child storage is fixed during a plan.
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
  // The rank of two folds that end apart, as their bases gave it, while the
  // forest keeps its revision; and the pairs whose bases are being compared,
  // each with where its rank waits in `_remaining`.
  struct Folds {
    Cursor x, y;
    bool operator==(const Folds&) const = default;
    struct Hash {
      std::size_t operator()(const Folds& f) const {
        std::uint64_t h = 0;
        for (const std::uint32_t v : {f.x.node, f.x.way, f.x.level, f.y.node, f.y.way, f.y.level})
          h = (h ^ v) * 0x100000001B3ull;
        return h;
      }
    };
  };
  std::unordered_map<Folds, int, Folds::Hash> _verdicts;
  std::uint32_t _verdictsOf = 0;
  struct Judged {
    std::size_t at;
    Folds folds;
  };
  std::vector<Judged> _judging;
  // Per node, its fold; and the nodes a count walked.
  std::vector<Fold> _folds;
  std::vector<std::pair<std::uint32_t, std::size_t>> _counted;
};

}  // namespace

struct Machine::Lookahead {
  explicit Lookahead(const Machine& text) : election(text, stacks) {
    // Room for the readings of a common split, taken at once.
    readings.reserve(8);
    live.reserve(8);
    next.reserve(8);
    spare.reserve(8);
    forks.open.reserve(8);
  }

  struct Lexed {
    const char* at = nullptr;
    Token token{};
    std::uint16_t mode = kNoToken;
    bool atCut = false;
  };

  Cactus stacks;
  Election election;
  // The readings, each read on in its place; the places of those of the round
  // and of the next, and the places free to take.
  std::vector<Ahead> readings;
  std::vector<std::uint32_t> live, next, spare;
  Forks forks;
  // The ways down the stack and the tokens shared by their lexer modes.
  Routes routes;
  std::array<Lexed, 8> tokens{};
  // The first token taken at each position.
  std::vector<Token> took;
  // The readings that fell in each of the last real token positions; the
  // nodes they stood on still to walk, and per node the last walk that met it.
  std::array<std::vector<Ahead::Trace>, kValidateShifts> falls;
  std::vector<std::uint32_t> stood;
  std::vector<std::uint32_t> walked;
  std::uint32_t walk = 0;
  // Where every reading of a window on the machine's own stack fell: the plan
  // of the one that read furthest, where the window opened, the real tokens
  // read before it fell, and whether the window read on in full rather than
  // tell its choice early.
  struct Furthest {
    std::vector<std::uint32_t> plan;
    const char* at = nullptr;
    Token tok{nullptr, 0};
    std::size_t depth = 0;
    std::size_t shifts = 0;
    bool full = false;
  } furthest;
};

Token Machine::lookahead_token(const char* p, std::uint16_t mode) {
  auto& tokens = lookahead->tokens;
  auto& read = tokens[mode % tokens.size()];
  if (read.at == p && read.mode == mode) {
    observe_end(read.atCut);
    return read.token;
  }
  const auto before = endReads;
  const Token token = t.modes[mode].read(*this, p, mode);
  read = {p, token, mode, endReads != before};
  return token;
}

void resolve(Machine& text, std::span<const Frame> stack, std::span<const std::uint32_t> above,
             const char* at, Token tok, Indented indented, std::uint32_t first,
             std::uint32_t count, std::uint32_t rereads, std::vector<std::uint32_t>& plan,
             Owed* owed) {
  const Tables& t = text.t;
  if (text.lookahead == nullptr) text.lookahead = new Machine::Lookahead(text);
  auto& [stacks, election, readings, live, next, spare, forks, routes, tokens, took, falls, stood,
         walked, walk, furthest] = *text.lookahead;
  stacks.clear(stack, above);
  const std::uint32_t top = stacks.base() - 1;
  if (rereads) {
    const Followed arms = followed(text, stacks, {top, 0, at, tok, indented}, first, count, rereads);
    first = arms.begin;
    count = arms.end - arms.begin;
    if (!arms.fallback && count == 1) {
      plan.assign(1, first);
      return;
    }
  }
  // The reading the plan is read from: where the first reading a round left
  // stood and the token it held, else those of the best reading refused.
  struct {
    Ahead::Trace trace{kNoStack, kNoStack, kNoStack};
    Token tok{nullptr, 0};
  } elected;
  // Refusals stay in the ring until kValidateShifts real tokens pass.
  // due counts the shifts left for the newest refusal.
  std::size_t round = 0;
  std::uint8_t due = 0;
  // The places real tokens were first taken from.
  std::size_t shifts = 0;
  readings.clear();
  live.clear();
  spare.clear();
  took.clear();
  forks.clear();
  routes.entries.clear();
  election.clear(static_cast<TextOffset>(at - text.src));
  // The place of a reading made to read on from `from`, which is none of them.
  const auto begun = [&](const Reading& from) {
    if (spare.empty()) {
      readings.emplace_back(text, stacks, from, routes);
      return static_cast<std::uint32_t>(readings.size() - 1);
    }
    const std::uint32_t place = spare.back();
    spare.pop_back();
    std::construct_at(&readings[place], text, stacks, from, routes);
    return place;
  };
  for (std::uint32_t arm = 0; arm < count; ++arm) {
    Ahead& r = readings[live.emplace_back(begun({top, first + arm, at, tok, indented}))];
    r.arm = r.path = stacks.choose(first + arm, kNoStack, kNoStack);
  }
  for (auto& group : falls) group.clear();
  for (;;) {
    // The readings furthest back take a token each; the others wait.
    const char* back = nullptr;
    for (const std::uint32_t place : live)
      if (const Ahead& r = readings[place]; !r.done && (back == nullptr || r.at < back)) back = r.at;
    next.clear();
    // Of the readings refused in the round, one that stands at a caret first,
    // then the one that read furthest.
    std::uint32_t fallen = kNoStack;
    std::erase_if(took, [&](Token u) { return text.src + u.begin(text) < back; });
    stacks.round();
    for (const std::uint32_t place : live)
      if (const Ahead& r = readings[place]; !r.done && r.at != back) stacks.wait(r.node);
    for (const std::uint32_t place : live) {
      if (Ahead& waits = readings[place]; waits.done || waits.at != back) {
        waits.stepped = false;
        next.push_back(place);
        continue;
      }
      // One reading takes its token, with those it forks into: from the
      // actions of the splits it meets, and down the other ways of the nodes
      // that stand for others.
      auto& open = forks.open;
      routes.pins.clear();
      for (std::uint32_t taking = place;;) {
        throwIfCancelled(text.stop);
        Exit exit = readings[taking].take();
        for (const Routes::Entry& way : routes.entries) {
          Ahead& other = readings[open.emplace_back(begun(way.reading))];
          other.arm = way.arm;
          other.invented = way.invented;
          other.again = way.again;
        }
        routes.entries.clear();
        Ahead& r = readings[taking];
        const Followed arms = exit == Exit::split
                                  ? followed(text, stacks, r, r.arms, r.armCount, r.rereads)
                                  : Followed{};
        if (arms.fallback && !forks.enter(r, r.arms)) exit = Exit::joined;
        // A forced reread owns only the forced prefix up to the next decision.
        if (count == 1 && (exit == Exit::joined || !arms.fallback || arms.end - arms.begin != 1)) {
          if (exit != Exit::joined) election.plan(r.trace(), plan);
          return;
        }
        if (exit == Exit::refused) {
          falls[round].push_back(r.trace());
          due = kValidateShifts;
          if (fallen == kNoStack) {
            fallen = taking;
          } else {
            const Ahead& best = readings[fallen];
            const bool caret = r.tok.terminal() == text.ended;
            const bool before = best.tok.terminal() == text.ended;
            const bool better = (caret && !before) || (caret == before && r.at > best.at);
            spare.push_back(better ? std::exchange(fallen, taking) : taking);
          }
        } else if (exit == Exit::split) {
          // A split met on the way: a reading goes on from each action.
          const Reading from = r.reading();
          const std::uint32_t path = stacks.revision() ? kNoStack : r.path;
          const std::uint32_t pending = r.arm;
          const TextOffset invented = r.invented;
          for (std::uint32_t arm = arms.end; arm-- > arms.begin;) {
            Ahead& branch = readings[open.emplace_back(begun(from))];
            branch.resume = arm;
            branch.arm = stacks.choose(arm, path, pending);
            branch.invented = invented;
            if (path != kNoStack) branch.path = branch.arm;
            // An action taken as a reading reads on again goes down the same way.
            branch.again.pin = routes.last();
          }
          spare.push_back(taking);
        } else if (exit == Exit::joined) {
          spare.push_back(taking);
        } else {
          r.done = exit == Exit::accepted;
          r.stepped = false;
          const Token taken = r.taken;
          // Tokens taken apart from one place are the lexer's to choose between.
          if (!r.done && taken.end != text.src + taken.begin(text)) {
            r.stepped = taken.terminal() != t.indentTerminal;
            const auto place = std::ranges::find_if(
                took, [&](Token u) { return u.begin(text) == taken.begin(text); });
            if (place == took.end()) {
              took.push_back(taken);
              shifts += r.stepped;
            } else if (place->head != taken.head || place->end != taken.end) {
              election.readApart(taken.begin(text) + r.invented);
            }
          }
          next.push_back(taking);
        }
        if (!forks.pending()) break;
        taking = open.back();
        open.pop_back();
      }
    }
    live.swap(next);
    if (live.size() > 1) {
      // Keep the elected reading among those that reached the end of the text.
      const auto first = std::ranges::find_if(live, [&](auto place) { return readings[place].done; });
      if (first != live.end()) {
        const auto end = std::remove_if(first + 1, live.end(), [&](std::uint32_t place) {
          if (!readings[place].done) return false;
          if (election.before(readings[place].node, readings[*first].node)) std::swap(*first, place);
          spare.push_back(place);
          return true;
        });
        live.erase(end, live.end());
      }
    }
    if (live.empty()) {
      if (fallen != kNoStack) elected = {readings[fallen].trace(), readings[fallen].tok};
      break;
    }
    if (fallen != kNoStack) spare.push_back(fallen);
    const Ahead& left = readings[live.front()];
    elected = {left.trace(), left.tok};
    if (left.stepped && due != 0) {
      if (++round == falls.size()) round = 0;
      falls[round].clear();
      --due;
    }
    // One reading is left once no node under it stands for others, and none
    // that fell may still be taken: told early, the choice is owed the real
    // tokens that put the last of them out of reach.
    if (live.size() == 1 &&
        (left.done || ((due == 0 || owed != nullptr) && !stacks.forks(left.node)))) {
      if (due != 0 && !left.done) {
        auto& after = (*owed)[due - 1];
        after = std::max(after, static_cast<TextOffset>(left.at - text.src) + 1u);
      }
      break;
    }
  }
  election.plan(elected.trace, plan);
  if (live.empty()) {
    if (text.ended != kEndOfInput && elected.tok.terminal() == text.ended) {
      text.forked = std::min(text.forked, tok.begin(text));
    } else {
      if (above.empty() && stack.data() == text.frames) {
        furthest.plan.assign(plan.begin(), plan.end());
        furthest.at = at;
        furthest.tok = tok;
        furthest.depth = stack.size();
        furthest.shifts = shifts;
        furthest.full = owed == nullptr;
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
          plan.resize(std::min(plan.size(), election.shared(fallen, plan, compared)));
          stood.assign(1, fallen.node);
          while (!stood.empty() && !plan.empty()) {
            std::uint32_t node = stood.back();
            stood.pop_back();
            for (; node != kNoStack && node >= stacks.base() && !met(node);
                 node = stacks.parent(node))
              stacks.others(node, [&](std::uint32_t other) {
                const Ahead::Trace stands{other, kNoStack, kNoStack};
                plan.resize(std::min(plan.size(), election.shared(stands, plan, compared)));
                stood.push_back(other);
              });
          }
        }
    }
  }
}

// What the conditions of a text found: per stack of states and place, whether
// the text read on from there makes its condition hold. It serves one end of
// text.
struct Machine::Conditions {
  // An initial state and its held token, or a stack node after a shift (from == kNoStack).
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
                       p.token ^ (std::uint64_t{p.indented.bracket} << 48), p.from);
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
  // The first unresolved request of a step. Entries stay in place as the table grows.
  decltype(found)::value_type* wanted = nullptr;
};

void Machine::read_to(const char* to, std::uint16_t ending) {
  if (end != to) mark = stop.stop_possible() ? src : to;
  end = to;
  ended = ending;
  blankLine = nullptr;
  if (lookahead) {
    lookahead->tokens = {};
    lookahead->furthest.plan.clear();
  }
  stretches.erase(stretches.begin(), stretches.lower_bound(std::uint64_t{kNoToken} << 48));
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

bool Machine::reads(std::uint32_t state, const char* from, Token tok, Indented indented) {
  if (conditions == nullptr) conditions = new Conditions;
  Conditions& kept = *conditions;
  Cactus& stacks = kept.stacks;
  const Conditions::Place initial{state, static_cast<TextOffset>(tok.end - src),
                                  indented, static_cast<TextOffset>(from - src), tok.head};
  // A step can ask several questions. Solve its first unknown before retrying it.
  const auto [hit, fresh] = kept.wanted ? std::pair{kept.found.find(initial), false}
                                       : kept.found.try_emplace(initial);
  if (!fresh) {
    if (hit == kept.found.end()) return false;
    observe_end(hit->second.atCut);
    return hit->second.value;
  }
  kept.wanted = &*hit;
  if (!kept.asked.empty()) return false;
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
    if (const auto mode = t.readMode(s, at.indented.muted()); mode != kNoToken && (next.head & kReplaced) == 0 &&
        (next.terminal() == kEndOfInput ||
         (next.terminal() != t.indentTerminal && next.terminal() != t.dedentTerminal))) {
      const Token read = observed(t.modes[mode].read(*this, src + next.begin(*this), mode));
      if (read.begin(*this) != next.begin(*this) || read.end == next.end) first = read;
    }
    asked.push_back({&result, open.size(), before});
    const auto node = stacks.intern(s, kNoStack);
    open.push_back({{node, 2 * s + 1, src + at.from, first, at.indented}, kNoStack, 0});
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
        const Conditions::Place at{r.node, static_cast<TextOffset>(r.at - src), r.indented};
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
        kept.found[trail[link].place] = {*told, endReads != trail[link].observedFrom};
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
    if (asked.empty()) return holds;
  }
}

Prediction predict_prefix(Machine& m, std::span<const PrefixArm> arms, const PrefixPath* path) {
  const char* at = m.tok.end;
  if (path) {
    if (path->stack.size() > static_cast<std::size_t>(m.top - m.frames) ||
        !std::equal(path->stack.begin(), path->stack.end(), m.top - path->stack.size(),
                    [](std::uint32_t state, Frame f) { return state == f.state; })) return {};
    for (const auto& [mode, terminal] : path->tokens) {
      const Token tok = m.t.modes[mode].read(m, at, mode);
      if (tok.hasGroup() || tok.terminal() != terminal || tok.end <= m.src + tok.begin(m)) return {};
      at = tok.end;
    }
  }
  // Only the arms of tied terminals tell a token several terminals read.
  if (m.tok.hasGroup() && arms.front().terminal == kNoToken) return {};
  std::uint32_t chosen = kNoStack;
  Token token{nullptr, 0};
  bool sole = !path;
  for (std::size_t i = 0; i < arms.size(); ++i) {
    const Token next = m.t.modes[arms[i].mode].read(m, at, arms[i].mode);
    if (next.hasGroup()) return {};
    const unsigned shifts = arms[i].shifts[next.terminal()];
    if (shifts == 0) {
      sole &= next.terminal() == m.t.terminalCount;
      continue;
    }
    if (arms[i].terminal != kNoToken && !m.takes_tied(m.tok, arms[i].terminal)) continue;
    // Each arm reads its own token: two that shift leave the text to tell.
    if (shifts == 1 || next.end <= m.src + next.begin(m) || token.end) return {};
    token = next;
    chosen = static_cast<std::uint32_t>(i);
  }
  if (chosen == kNoStack) return {};
  return {m.arms + chosen, sole ? static_cast<TextOffset>(token.end - m.src) : 0};
}

Prediction predict_cell(Machine& m, const PrefixTable& table) {
  const std::size_t cell = m.arms - table.first;
  if (cell >= table.wayOf.size() || table.wayOf[cell] == 0) return {};
  const PrefixWay& way = table.ways[table.wayOf[cell] - 1];
  if (way.depth != 0 && static_cast<std::size_t>(m.top - m.frames) <= way.depth) return {};
  std::uint32_t plan = way.fallback;
  if (way.count != 0) {
    const std::span states{table.states + way.contexts, way.count};
    const std::uint32_t state = m.top[-static_cast<std::ptrdiff_t>(way.depth) - 1].state;
    const auto found = std::ranges::lower_bound(states, state);
    if (found != states.end() && *found == state)
      plan = table.plans[way.contexts + (found - states.begin())];
  }
  if (plan == kNoPlan) return {};
  if ((plan & kPlanArm) != 0) return {m.arms + (plan & ~kPlanArm)};
  const PrefixPath* path = nullptr;
  if ((plan & kPlanRoute) != 0) {
    const PrefixRoute& route = table.routes[plan & ~kPlanRoute];
    plan = route.plan;
    path = route.path;
  }
  return predict_prefix(m, {table.arms + table.planAt[plan], table.arms + table.planAt[plan + 1]}, path);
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
    resolve(m, {m.frames, m.top}, {}, m.at, m.tok, m.indented, m.arms, m.armCount, m.rereads, m.plan,
            owed);
    if (m.plan.empty()) return kNoStack;
  }
  return m.plan[m.planned++];
}

bool follow_furthest(Machine& m) {
  if (m.lookahead == nullptr) return false;
  auto& f = m.lookahead->furthest;
  const auto here = [&] {
    return !f.plan.empty() && f.at == m.at && f.tok.end == m.tok.end && f.tok.head == m.tok.head &&
           f.depth == static_cast<std::size_t>(m.top - m.frames) && f.plan.front() >= m.arms &&
           f.plan.front() < m.arms + m.armCount;
  };
  if (!here()) return false;
  // A window that told its choice early is read again in full.
  if (!f.full) {
    std::vector<std::uint32_t> cut;
    resolve(m, {m.frames, m.top}, {}, m.at, m.tok, m.indented, m.arms, m.armCount, m.rereads, cut);
    if (!f.full || !here()) return false;
  }
  if (f.shifts < kValidateShifts) return false;
  m.plan.swap(f.plan);
  m.planned = 0;
  f.plan.clear();
  return true;
}

bool takes(Machine& text, Cactus& stacks, const Reading& from,
           std::uint32_t first, std::uint32_t count, std::uint16_t terminal, Token* shifted) {
  // A query walks down the way each reading pins.
  struct Query {
    Token token;
    std::uint16_t terminal;
    Walk<Routes::Again> walk{};
    Token found{};
    bool matched = false;
  };
  // A query that waits for whether the ordinary actions of `split` take its token.
  struct Pending {
    Query parent;
    Explorer split;
    std::map<SplitSite, std::optional<bool>>::iterator answer;
  };
  Query q{from.tok, terminal};
  q.walk.branch(from, {first, first + count, false}, {});
  std::vector<Pending> pending;
  std::map<SplitSite, std::optional<bool>> answers;
  Routes routes;
  const auto branch = [&](const Explorer& x, bool taken) {
    q.walk.branch(x, followed(x.arms, x.armCount, x.rereads, taken), {});
  };
  for (;;) {
    if (q.walk.open.empty() || (q.matched && q.terminal == kNoToken)) {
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
    const auto step = q.walk.open.back();
    q.walk.open.pop_back();
    throwIfCancelled(text.stop);
    Explorer x(text, stacks, step.reading, {.routes = &routes, .keepShift = false});
    const Exit exit = step_down(x, step.context);
    for (const Routes::Entry& way : routes.entries) q.walk.open.push_back({way.reading, way.again});
    routes.entries.clear();
    const auto same = [&](Token tok) {
      return tok.end == q.token.end && tok.begin(text) == q.token.begin(text) &&
             ((tok.head ^ q.token.head) & (kReplaced | kMixedIndent)) == 0 &&
             ((tok.terminal() == q.token.terminal() && ((tok.head ^ q.token.head) & kLiteralBranch) == 0) ||
              ((tok.head & kTold) && !(q.token.head & kTold) && text.rank(tok) == text.rank(q.token)));
    };
    if (exit == Exit::accepted && q.terminal == kNoToken) q.matched = true;
    // Each reading shifts the token it reads itself; of `terminal`, the longest.
    if (exit == Exit::shifted && x.taken.begin(text) == q.token.begin(text)) {
      if (q.terminal == kNoToken) {
        q.matched = same(x.taken);
      } else if (x.taken.terminal() == q.terminal && (!q.found.end || x.taken.end > q.found.end)) {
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
    const auto [answer, fresh] = answers.try_emplace(x.site(x.arms), std::nullopt);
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
          !std::all_of(m.src + node.begin, m.src + node.end,
                       [](char c) { return c == ' ' || c == '\t' || c == '\f' || c == '\v'; }));
}

// Check the outstanding elections against the last real tokens of the refused text.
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

CURSIV_NOINLINE Exit run_splits(Machine& m, bool* retry, FunctionRef<bool()> stops) {
  Exit exit = Exit::split;
  struct Choice { std::uint32_t arm; bool continuation, confirmed = false; };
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
  do {
    if (stops()) break;
    Prediction prediction;
    const bool advanced = sites.empty() || m.tape.records() != records;
    const auto next = arm(m, retry && advanced ? &prediction : nullptr, retry ? &owed : nullptr);
    const bool predicted = prediction.arm != kNoStack;
    if (predicted) {
      // At most the frame spanning the previous record boundary and its
      // suffix changed. Reuse the part that still matches the last snapshot.
      Frame* from = m.frames + m.standing(records);
      if (!sites.empty() && static_cast<std::size_t>(from - m.frames) >= sites.back().keep) {
        const auto start = sites.size() == 1 ? 0 : sites[sites.size() - 2].end;
        const auto offset = static_cast<std::size_t>(from - m.frames) - sites.back().keep;
        if (offset < frames.size() - start)
          from = std::mismatch(from, m.top, frames.begin() + start + offset, frames.end(),
                               [](Frame a, Frame b) { return a.state == b.state; }).first;
      }
      frames.insert(frames.end(), from, m.top);
      sites.push_back({choices.size(), static_cast<std::size_t>(from - m.frames), frames.size(),
                       m.tok, m.indented, static_cast<TextOffset>(m.at - m.src), m.arms, m.armCount, m.rereads,
                       prediction.soleEnd, m.tape.records()});
      records = m.tape.records();
    }
    if (!sites.empty()) choices.push_back({next, !predicted && m.planned > 1});
    if (next == kNoStack) {
      exit = Exit::refused;
      break;
    }
    m.resume = next;
    exit = m.t.drive(m);
    if (predicted) sites.back().limit = m.tape.records();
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
    unsigned need = s.choice + 1 < choices.size() && choices[s.choice + 1].confirmed ? 1 : kValidateShifts;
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
    resolve(m, stack, {}, m.src + s.at, s.token, s.indent, s.first, s.count, s.rereads, plan);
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
  if (exit == Exit::split) [[unlikely]] return run_splits(m, retry, stops);
  if (retry) *retry = false;
  return exit;
}

}  // namespace cursiv::engine
