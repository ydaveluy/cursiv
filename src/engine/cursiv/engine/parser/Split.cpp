#include "cursiv/engine/parser/Split.hpp"

#include <algorithm>
#include <array>
#include <bit>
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
#include "cursiv/engine/parser/StampedMap.hpp"

namespace cursiv::engine {

namespace {

// A reading at a token boundary and its choices since the search began.
struct Ahead : Reading {
  std::uint32_t arm = kNoStack;
  TextOffset invented = 0;
  bool done = false, stepped = false;

  struct Trace {
    std::uint32_t node, arm;
  };
  Trace trace() const { return {node, arm}; }
};

// A split whose fallbacks wait for every stack that comes to stand with its
// own, each of which asks it again: what it answered when `made` nodes were
// made.
struct Waiting : Ahead {
  Arms arms;
  Followed told;
  std::size_t made = 0;
};

}  // namespace

bool Explorer::visited(std::uint32_t reduction, const char* p,
                       Token held) const {
  const auto closure = options.closure;
  return !closure->seen
              .insert({node, fresh, reduction,
                       static_cast<TextOffset>(p - text.src),
                       held.end ? static_cast<TextOffset>(held.end - text.src)
                                : kNoStack,
                       held.head, closure->context, indented})
              .second;
}

namespace {

std::uint64_t path_key(std::uint32_t group, std::uint32_t start,
                       std::span<const std::uint32_t> path) {
  std::uint32_t hash = (group ^ start) * 16777619u;
  for (auto child : path) hash = (hash ^ child) * 16777619u;
  return (std::uint64_t{group} << 32) | hash;
}

}  // namespace

std::uint32_t Cactus::place_of(const Node& n) {
  auto key = n.held + std::bit_cast<std::uint64_t>(n.indent) + n.state +
             (std::uint64_t{n.end} << 16) + n.heldEnd + (n.tag >> kTagBits);
  if ((n.tag & (kPlain | kWith)) != 0) key ^= n.parent * 0x85EBCA6Bu;
  return static_cast<std::uint32_t>((key * 0x9E3779B97F4A7C15ull) >> 32);
}

CURSIV_ALWAYS_INLINE inline std::uint32_t& Cactus::slot_for(const Node& n,
                                                            auto matches) {
  auto& index = (n.tag & kPlain) != 0 ? _plain : _front;
  const auto mask = index.slots.size() - 1;
  const auto fits = [&](auto slot) {
    return slot < index.base || matches(slot - index.base);
  };
  // Heads usually differ by state. On collision use the whole place.
  if ((n.tag & (kPlain | kWith)) == 0) {
    auto& head = index.slots[n.state & mask];
    if (fits(head)) return head;
  }
  for (auto i = place_of(n);; ++i) {
    auto& slot = index.slots[i & mask];
    if (fits(slot)) return slot;
  }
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

std::uint32_t Cactus::intern_node(std::uint32_t state, std::uint32_t parent) {
  const auto count = static_cast<std::uint32_t>(_nodes.size());
  const Node sought{state, 0, 0, kNoHeldEnd, parent, kPlain};
  const auto same = [&](const Node& n) {
    return (n.tag & kPlain) != 0 && n.state == state && n.parent == parent;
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
                            std::uint32_t group) {
  if (!_front.room) [[unlikely]]
    grow(_front);
  const auto tag = place.invented << kTagBits;
  Node sought{state, place.end, heldHead, heldEnd,  parent,
              tag,   0,         kNoStack, kNoStack, place.indent};
  std::uint32_t* slot = nullptr;
  if (group == kNoStack) {
    slot = &slot_for(sought, [&](auto at) {
      const Node& n = _nodes[at];
      return n.state == state && n.end == place.end && n.held == heldHead &&
             n.heldEnd == heldEnd && (n.tag & ~(kPassed | kStands)) == tag &&
             std::bit_cast<std::uint64_t>(n.indent) ==
                 std::bit_cast<std::uint64_t>(place.indent);
    });
    if (*slot >= _front.base) group = _base + (*slot - _front.base);
  }
  if (group != kNoStack) [[unlikely]] {
    const auto& head = _nodes[group - _base];
    if (head.parent == parent) return add_way(group, made);
    sought.tag |= kWith;
    sought.last = group;
    // The head links to its second member directly. Later members need slots.
    if (head.next == kNoStack) {
      slot = nullptr;
    } else {
      if (_nodes[head.next - _base].parent == parent)
        return add_way(head.next, made);
      slot = &slot_for(sought, [&](auto at) {
        const auto& n = _nodes[at];
        return (n.tag & kWith) != 0 && n.last == group && n.parent == parent;
      });
      if (*slot >= _front.base)
        return add_way(_base + (*slot - _front.base), made);
    }
  }
  const auto count = static_cast<std::uint32_t>(_nodes.size());
  const auto node = _base + count;
  _nodes.emplace_back(state, place.end, heldHead, heldEnd, parent, sought.tag,
                      0u, kNoStack, sought.last, place.indent, made);
  if (slot) {
    *slot = _front.base + count;
    --_front.room;
  }
  if (group == kNoStack) [[likely]]
    return {node, false};
  auto& head = _nodes[group - _base];
  if ((head.tag & kPassed) != 0 && _late == kNoStack) _late = node;
  _nodes[(slot ? head.last : group) - _base].next = node;
  head.last = node;
  head.tag |= kStands;
  _joined = true;
  return {node, true};
}

Cactus::Pushed Cactus::add_way(std::uint32_t node, Derivation made) {
  const Pushed pushed{node, true};
  auto& head = _nodes[node - _base].first;
  const auto children = kids(made);
  const auto same = [&](std::uint32_t at) {
    const auto& known = way(node, at);
    return known.production == made.production &&
           std::ranges::equal(children, kids(known));
  };
  const auto reuse = [&] {
    _kids.resize(_kids.size() - made.count - made.units);
    return pushed;
  };
  if (same(head)) return reuse();
  const auto id = static_cast<std::uint32_t>(_ways.size()) + 1;
  if (next_way(head) == kNoStack) {
    _ways.push_back({made, head, id, 0});
  } else {
    const auto group = _ways[head - 1].group;
    if ((group != head && same(group)) || same(next_way(group))) return reuse();
    auto& last =
        _alternatives.try_emplace(path_key(group, made.production, children), 0)
            .first;
    for (auto at = last; at; at = _ways[at - 1].collision)
      if (same(at)) return reuse();
    _ways.push_back({made, head, group, last});
    last = id;
  }
  head = id;
  return pushed;
}

void Cactus::append_reverse(std::vector<std::uint32_t>& out,
                            std::uint32_t choice) const {
  for (; choice != kNoStack; choice = _choices[choice].pending)
    out.push_back(_choices[choice].arm);
}

void Cactus::noted(std::uint32_t top, std::uint32_t node, std::uint32_t count) {
  if (node - _fresh >= _seenOf.size())
    _seenOf.resize(_nodes.size() + _base - _fresh, 0u);
  auto& last = _seenOf[node - _fresh];
  const auto links = std::span(_kids).last(count);
  const auto path = [&](const Seen& seen) {
    return std::span(_seenLinks).subspan(seen.links, seen.count);
  };
  std::uint32_t* indexed = nullptr;
  if (last != 0) {
    const auto same = [&](const Seen& seen) {
      return seen.top == top && std::ranges::equal(links, path(seen));
    };
    const Seen& before = _seen[last - 1];
    if (same(before)) return;
    if (const auto* first = _walkIndex.find(path_key(node, top, links)))
      for (auto at = *first; at; at = _seen[at - 1].collision)
        if (same(_seen[at - 1])) return;
    indexed =
        &_walkIndex.try_emplace(path_key(node, before.top, path(before)), 0)
             .first;
  }
  const auto start = _seenLinks.size();
  try {
    if (count) _seenLinks.insert(_seenLinks.end(), links.begin(), links.end());
    _seen.push_back({top, static_cast<std::uint32_t>(start), count, last, 0});
  } catch (...) {
    _seenLinks.resize(start);
    throw;
  }
  if (indexed) _seen[last - 1].collision = std::exchange(*indexed, last);
  last = static_cast<std::uint32_t>(_seen.size());
}

std::uint32_t Cactus::alone(std::uint32_t node, std::uint32_t member) {
  const auto kept = _kids.size();
  for (const auto fork = first_of(member); node != fork; node = parent(node))
    _kids.push_back(node);
  _kids.push_back(member);
  for (node = parent(member); _kids.size() != kept; _kids.pop_back()) {
    Node made = _nodes[_kids.back() - _base];
    made.parent = node;
    made.tag = (made.tag & ~(kPassed | kStands | kWith)) | kClosed;
    made.next = made.last = kNoStack;
    node = _base + static_cast<std::uint32_t>(_nodes.size());
    _nodes.push_back(made);
  }
  return node;
}

void Cactus::close(std::uint32_t node) {
  const auto kept = _kids.size();
  for (_kids.push_back(node); _kids.size() != kept;) {
    const auto at = _kids.back();
    _kids.pop_back();
    if (whole(at)) continue;
    _nodes[at - _base].tag |= kClosed;
    _kids.push_back(parent(at));
    others(at, [&](std::uint32_t member) { _kids.push_back(member); });
  }
}

void Cactus::asked(std::uint32_t top) {
  for (auto at = top; at != kNoStack && at >= _fresh; at = parent(at)) {
    Node& n = _nodes[at - _base];
    // A node `intern` made gains no parent.
    if ((n.tag & kPlain) != 0) return;
    n.tag |= kPassed;
    if (at != top) noted(top, at, 0);
  }
}

std::uint32_t Cactus::descend(std::uint32_t top, std::uint32_t node,
                              std::uint32_t count, std::uint32_t done,
                              Routes& routes, bool keep) {
  routes.save(*this);
  if (keep && _kids.capacity() == 0) _kids.reserve(32);
  routes.top = top;
  auto pin = routes.head;
  // Whether it took each node's own way so far.
  bool own = true;
  for (; count != 0; --count, ++done) {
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
        const bool takes = keep && (!_parts || own);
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
        _parts = true;
      }
      // Else it came to stand for others after the way was pinned: its own.
      own &= taken == node;
      node = _nodes[taken - _base].parent;
    }
    if (keep) _kids.push_back(taken);
  }
  return node;
}

[[gnu::flatten]] void Explorer::push(std::uint32_t state,
                                     std::uint32_t production, Token held) {
  if (options.routes && options.keepShift) [[likely]] {
    node = made(state, held, production);
  } else {
    if (options.closure) fresh = left > fresh ? 0 : fresh - left + 1;
    node = options.keepShift ? stacks.intern(state, node)
                             : stacks.probe(state, node);
    if (options.routes && stacks.parts()) events = kParted;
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
  const Derivation way{.production = production,
                       .kids = stacks.kept() - left - climbed,
                       .count = static_cast<std::uint16_t>(left),
                       .units = static_cast<std::uint16_t>(climbed),
                       .arm = arm};
  climbed = 0;
  const Cactus::Place place{read(), invented, indented};
  const bool split = stacks.parts();
  if (split) [[unlikely]]
    options.routes->arm = arm;
  const auto pushed =
      split && stacks.grouped()
          ? stacks.push_group(state, node, place, held.head, heldEnd, way,
                              *this)
          : stacks.push(state, node, place, held.head, heldEnd, way);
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
  const Reading start{top, x.resume, x.at, tok, x.indented};
  for (const auto path : forks)
    entries.push_back({start, arm, x.invented, {again, p, cell, path}});
  forks.clear();
}

bool Explorer::parted(State<Explorer>* again, const char* p, NodeCount cell,
                      const char* tokenEnd, std::uint64_t tokenHead) {
  Routes& routes = *options.routes;
  if (!routes.forks.empty()) [[unlikely]]
    routes.branch(*this, again, p, cell, {tokenEnd, tokenHead});
  routes.follow(kNoStack);
  const bool met =
      (std::exchange(events, 0) & kMet) != 0 ||
      (options.closure && visited(kNoProduction, p, {tokenEnd, tokenHead}));
  const auto member = stacks.take_late();
  if (member != kNoStack) {
    // Continue at this goto only when no other reading needs the new parent.
    const auto first = stacks.first_of(member);
    if (met && member == node && p == at && stacks.next(member) == kNoStack &&
        !stacks.walks_from(first)) {
      throwIfCancelled(text.stop);
      ++text.explored;
      stacks.pinned(true, member);
      node = first;
      return false;
    }
    routes.replay(stacks, text.src, member);
  }
  stacks.pinned(false);
  return met;
}

void Memo::lose() { _node = 0; }

void Memo::start(const Machine& m, const char* at, Token tok) {
  _places.assign(1, static_cast<TextOffset>(at - m.src));
  answer(m, tok);
  _put.clear();
  _furthest = 0;
  _frames = 0;
}

void Memo::told(std::uint64_t question, std::uint64_t answer) {
  const std::uint32_t first = _nodes[_node].next;
  if (answer == kUntold || (first & kPlanned) != 0 ||
      (first != 0 && _nodes[first].question != question))
    return lose();
  std::uint32_t node = after(first, answer);
  if (node == 0) {
    node = static_cast<std::uint32_t>(_nodes.size());
    _nodes.push_back({question, answer, 0, first});
    _nodes[_node].next = node;
  }
  _node = node;
}

void Memo::frame(std::uint32_t depth, std::uint32_t state) {
  if (_node == 0) return;
  if (depth >= 64) return lose();
  const std::uint64_t bit = std::uint64_t{1} << depth;
  if ((_frames & bit) != 0) return;
  _frames |= bit;
  told(kFrame << 62 | depth, state);
}

void Memo::lexed(const Machine& m, const char* at, std::uint16_t mode,
                 Token tok) {
  if (_node == 0) return;
  const auto from = static_cast<TextOffset>(at - m.src);
  if (from > _furthest) {
    _furthest = from;
    _put.clear();
  }
  const Put put{kLex << 62 | mode, from, 0, 0};
  if (std::ranges::find(_put, put) != _put.end()) return;
  _put.push_back(put);
  const auto place = this->place(from);
  if ((place & 1) == 0) return lose();
  told(kLex << 62 | place << 16 | mode, answer(m, tok));
}

void Memo::asked(const Machine& m, const char* p, Ask ask,
                 std::uint32_t operand, Token tok, bool holds) {
  if (_node == 0) return;
  const Asked question{ask, operand, marks(tok)};
  const auto at = std::ranges::find(_asks, question) - _asks.begin();
  if (static_cast<std::size_t>(at) == _asks.size()) _asks.push_back(question);
  const Put put{kAsk << 62 | static_cast<std::uint64_t>(at),
                static_cast<TextOffset>(p - m.src), tok.begin(),
                static_cast<TextOffset>(tok.end - m.src)};
  if (std::ranges::find(_put, put) != _put.end()) return;
  _put.push_back(put);
  const auto from = place(put.from), begin = place(put.begin),
             end = place(put.end);
  if ((from & begin & end & 1) == 0) return lose();
  told(kAsk << 62 | from << 48 | begin << 40 | end << 32 |
           static_cast<std::uint64_t>(at),
       holds);
}

void Memo::keep(const std::vector<std::uint32_t>& plan, TextOffset owed) {
  if (_node == 0 || _nodes[_node].next != 0) return;
  const std::uint64_t place = owed == 0 ? 1 : this->place(owed - 1);
  if ((place & 1) == 0) return;
  _nodes[_node].next = kPlanned | static_cast<std::uint32_t>(_plans.size());
  _plans.push_back(
      {static_cast<std::uint32_t>(_arms.size()),
       static_cast<std::uint32_t>(plan.size()),
       owed == 0 ? kNoStack : static_cast<std::uint32_t>(place / 2)});
  _arms.insert(_arms.end(), plan.begin(), plan.end());
}

bool Memo::recall(Machine& m, Cactus& stacks, TextOffset& owed) {
  stacks.memo = nullptr;
  const char* const begin = m.src + m.tok.begin();
  const std::uint64_t cell = std::uint64_t{m.arms.first} << 34 |
                             std::uint64_t{m.tok.end == begin} << 33 |
                             std::uint64_t{m.at == begin} << 32 | marks(m.tok);
  const std::uint32_t* const known = _roots.find(cell);
  // The first exploration of a cell on such a token is not kept: most never
  // come back.
  if (known == nullptr) {
    if (_nodes.size() >= kMostNodes) return false;
    _roots.try_emplace(cell, static_cast<std::uint32_t>(_nodes.size()));
    _nodes.push_back({});
    return false;
  }
  const std::uint32_t root = *known;
  start(m, m.at, m.tok);
  for (std::uint32_t node = root; node != 0;) {
    const std::uint32_t first = _nodes[node].next;
    if ((first & kPlanned) != 0) {
      const Plan& known = _plans[first & ~kPlanned];
      const auto arms = _arms.begin() + known.begin;
      m.plan.assign(arms, arms + known.count);
      owed = known.owed == kNoStack ? 0 : _places[known.owed] + 1;
      return true;
    }
    if (first == 0) break;
    const std::uint64_t question = _nodes[first].question;
    std::uint64_t told = kUntold;
    const auto from = [&](unsigned shift) {
      return _places[(question >> shift & 0xFF) >> 1];
    };
    switch (static_cast<Kind>(question >> 62)) {
      case kFrame: {
        const auto depth = static_cast<std::uint32_t>(question);
        const auto size = static_cast<std::size_t>(m.top - m.frames);
        told = depth < size ? m.frames[size - 1 - depth].state : kNoStack;
        break;
      }
      case kLex: {
        const auto mode = static_cast<std::uint16_t>(question);
        told = answer(m, m.t.modes[mode].read(m, m.src + from(16), mode));
        break;
      }
      case kAsk: {
        const Asked& asked = _asks[static_cast<std::uint32_t>(question)];
        Explorer x(m, stacks, {0, 0, m.at, m.tok, m.indented});
        told = asked.ask(x, m.src + from(48),
                         Token{m.src + from(32),
                               std::uint64_t{from(40)} << 32 | asked.marks},
                         asked.operand);
        break;
      }
    }
    node = after(first, told);
  }
  if (_nodes.size() >= kMostNodes) return false;
  start(m, m.at, m.tok);
  _node = root;
  stacks.memo = this;
  return false;
}

namespace {

// A derivation and the level reached in its unit chain: at `level` of the
// units `list` that its goto crossed, then on the last of its first `units`
// units. An original frame has no way.
struct Cursor {
  std::uint32_t node = kNoStack;
  std::uint32_t way = kNoStack;
  std::uint16_t level = 0;
  std::uint16_t units = 0;
  std::uint32_t list = 0;
  std::uint32_t passed = kNoProduction;
  bool operator==(const Cursor&) const = default;
};

// The order among the ways a node was made. Where they read different tokens
// from one place, the lexer's choice at the first tells; else the first
// decision that differs, met by a reading from the top down, tells.
class Election {
 public:
  Election(const Machine& text, Cactus& stacks)
      : t(text.t), text(text), stacks(stacks), stop(text.stop) {}

  // Forgets what was elected. The frames end where the readings begin, at
  // `origin`.
  void clear(TextOffset origin) {
    _origin = origin;
    _frozen = 0;
    dropped.clear();
    _need = kNoStack;
    _waiting.clear();
    _remaining.clear();
    _open.clear();
    _verdicts.clear();
    _folds.clear();
    _revision = 0;
    _apart.clear();
    _scans.clear();
    _trails.resize(1);
    _trailOf.clear();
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
    if (!apart(x, std::max(read(a), read(b)))) return 0;
    return lexed(above(x, a), above(x, b));
  }

  // Tokens at this place differ in length or rank. Elections spanning it
  // compare tokens first.
  void readApart(TextOffset place) {
    const auto at = std::ranges::lower_bound(_apart, place);
    if (at == _apart.end() || *at != place) _apart.insert(at, place);
  }

  // The twins preferred, each with the one it stands for from then on.
  std::vector<std::pair<std::uint32_t, std::uint32_t>> dropped;

  // Earlier nodes can gain no more ways. A sole path leaves no lexical
  // differences for later elections to compare.
  void freeze(bool sole) {
    _frozen = stacks.size();
    if (!_apart.empty() && sole && !stacks.branched() && !stacks.revision())
      _apart.clear();
  }

  // Of two stacks of one state over one parent, on which every reading goes on
  // alike, the one the order prefers: -1 for `a`, 1 for `b`, 0 where what they
  // read next may tell.
  int twins(std::uint32_t a, std::uint32_t b) {
    if (std::max(a, b) - stacks.base() >= _frozen || !_apart.empty()) return 0;
    const int rank = before(a, b) ? -1 : 1;
    if (rank > 0) std::swap(a, b);
    if (goes_on(a, b)) return 0;
    dropped.emplace_back(a, b);
    return rank;
  }

  // The split actions in reading order. A merged reading takes its choices from
  // the elected ways.
  void plan(const Ahead::Trace& trace, std::vector<std::uint32_t>& out) {
    const auto begin = out.size();
    stacks.append_reverse(out, trace.arm);
    for (auto top = trace.node; top != kNoStack && top >= stacks.base();
         top = stacks.parent(top)) {
      // Walk the first child directly. Elections keep their own work above
      // the siblings waiting on the token stack.
      auto node = top;
      for (;;) {
        while (node >= stacks.base()) {
          throwIfCancelled(stop);
          const auto& way = selected(node);
          stacks.append_reverse(out, way.arm);
          if (!way.count) break;
          const auto children = stacks.kids(way);
          for (auto k = children.size(); k > 1; --k)
            _open.push_back(children[k - 1]);
          node = children.front();
        }
        if (_open.empty()) break;
        node = _open.back();
        _open.pop_back();
      }
    }
    std::reverse(out.begin() + begin, out.end());
  }

  // What `shared` found of one plan: per node, where its own actions stop
  // matching the plan and where those of its stack do, each with whether all
  // match; and the work lists of the comparison (`open`, `spine`, `listed`).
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
  CURSIV_COLD CURSIV_NOINLINE std::size_t shared(
      const Ahead::Trace& trace, std::span<const std::uint32_t> plan,
      Compared& found) {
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
      if (whole)
        std::tie(at, whole) = matched(found.spine.back(), at, plan, found);
      Compared::Node& kept = compared(found, found.spine.back());
      kept.stackKnown = true;
      kept.stack = at;
      kept.stackWhole = whole;
    }
    return whole ? along(trace.arm, at, plan, found).first : at;
  }

  // Compare two symbols reached over the same parent.
  bool before(std::uint32_t a, std::uint32_t b) {
    if (const int lex = lexical(a, b); lex != 0) return lex < 0;
    _remaining.push_back({{a}, {b}});
    for (;;) {
      const int rank = order(0);
      if (_need == kNoStack) return rank < 0;
      elected(_need);
    }
  }

 private:
  // Later siblings or outer turns, in reverse reading order. One with a `rank`
  // gives it without comparing, once those above it tie.
  struct Comparison {
    Cursor left, right;
    bool turn = false;
    int rank = 0;
  };
  // Way zero has no successor.
  const Derivation& selected(std::uint32_t node) {
    auto best = stacks.ways(node);
    if (stacks.next_way(best) != kNoStack) best = elected(node);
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
    std::uint32_t at = from;
    bool whole = true;
    found.open.push_back({root, from, 0});
    while (!found.open.empty()) {
      throwIfCancelled(stop);
      auto& [node, start, done] = found.open.back();
      auto& known = compared(found, node);
      if (done == 0 && known.known && known.from == start) {
        at = known.to;
        whole = known.whole;
      } else {
        const auto& made = selected(node);
        if (at >= plan.size()) whole = false;
        if (whole && done < made.count) {
          const auto kid = stacks.kids(made)[made.count - ++done];
          if (kid >= stacks.base()) found.open.push_back({kid, at, 0});
          continue;
        }
        if (whole) std::tie(at, whole) = along(made.arm, at, plan, found);
        known.known = true;
        known.from = start;
        known.to = at;
        known.whole = whole;
      }
      found.open.pop_back();
    }
    return {at, whole};
  }

  // Where the choices from `choice` back to its last node stop matching `plan`
  // read from `at` oldest first, and whether all of them match.
  std::pair<std::uint32_t, bool> along(std::uint32_t choice, std::uint32_t at,
                                       std::span<const std::uint32_t> plan,
                                       Compared& found) const {
    if (choice == kNoStack) return {at, true};
    found.listed.clear();
    stacks.append_reverse(found.listed, choice);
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
        _waiting.emplace_back(node, best, stacks.next_way(best),
                              _remaining.size());
      }
      auto& [node, best, other, base] = _waiting.back();
      if (other == kNoStack) {
        // A node of one way was asked for its tokens.
        if (stacks.next_way(stacks.ways(node)) == kNoStack) scan(node, best);
        if (_need == kNoStack) {
          stacks.settle(node, best);
          _waiting.pop_back();
        }
        continue;
      }
      int rank = 0;
      if (_remaining.size() == base) {
        if (apart(stacks.parent(node), read(node))) {
          if (!scan(node, other) || !scan(node, best)) continue;
          rank = lexed(scanned(node, other).trail, scanned(node, best).trail);
        }
        if (rank == 0) _remaining.push_back(parted(node, other, best));
      }
      if (rank == 0) rank = order(base);
      if (_need != kNoStack) continue;
      if (rank < 0) best = other;
      other = stacks.next_way(other);
    } while (!_waiting.empty());
    return stacks.ways(root);
  }

  // Whether tokens differ in length or rank between `parent` and `end`.
  [[nodiscard]] bool apart(std::uint32_t parent, TextOffset end) const {
    if (_apart.empty()) return false;
    const auto past = std::ranges::lower_bound(_apart, end);
    return past != _apart.begin() && past[-1] >= read(parent);
  }
  // How far the text is read at a node, zero for a frame.
  [[nodiscard]] TextOffset read(std::uint32_t node) const {
    return node >= stacks.base() && node != kNoStack ? stacks.stand(node).at
                                                     : 0;
  }

  // A trail tells what tokens a text was read as, the same for the same tokens:
  // one token, or two trails whose places first differ at `bit`, the lower ones
  // on the left. Trail zero is empty.
  struct Trail {
    TextOffset place = 0, bit = 0;
    std::uint32_t left = 0, right = 0;
    bool operator==(const Trail&) const = default;
    struct Hash {
      std::size_t operator()(const Trail& t) const {
        return ((t.left * 16777619ull ^ t.right) * 16777619ull ^ t.place) *
                   16777619ull ^
               t.bit;
      }
    };
  };
  std::uint32_t interned(const Trail& trail) {
    const auto [id, fresh] =
        _trailOf.try_emplace(trail, static_cast<std::uint32_t>(_trails.size()));
    if (fresh) _trails.push_back(trail);
    return id;
  }
  // The trail of `a` then `b`.
  std::uint32_t joined(std::uint32_t a, std::uint32_t b) {
    if (a == 0 || b == 0) return a | b;
    const Trail x = _trails[a], y = _trails[b];
    const TextOffset bit = std::bit_floor(x.place ^ y.place);
    if (x.bit >= bit && x.bit > y.bit)
      return interned({x.place, x.bit, x.left, joined(x.right, b)});
    if (y.bit > bit)
      return interned({x.place, y.bit, joined(a, y.left), y.right});
    return interned({x.place, bit, a, b});
  }
  // The lexer's choice at the first place where two trails hold different
  // tokens: -1 for `a`, 1 for `b`, 0 where none does.
  int lexed(std::uint32_t a, std::uint32_t b) {
    while (a != b && a != 0 && b != 0) {
      const Trail x = _trails[a], y = _trails[b];
      const TextOffset bit = std::max(x.bit, y.bit);
      if (std::bit_floor(x.place ^ y.place) > bit) return 0;
      if (bit == 0) {
        // A token holds its end on the left and its rank on the right.
        if (x.left != y.left) return x.left > y.left ? -1 : 1;
        return x.right < y.right ? -1 : 1;
      }
      const auto halves = [bit](const Trail& t, std::uint32_t id) {
        if (t.bit == bit) return std::pair(t.left, t.right);
        return (t.place & bit) == 0 ? std::pair(id, 0u) : std::pair(0u, id);
      };
      const auto [under, past] = halves(x, a);
      const auto [low, high] = halves(y, b);
      if (const int rank = lexed(under, low); rank != 0) return rank;
      a = past;
      b = high;
    }
    return 0;
  }

  // Forgets what a new way in the forest may change.
  void renew() {
    if (_revision == stacks.revision()) return;
    _revision = stacks.revision();
    _verdicts.clear();
    _scans.clear();
  }

  // How many children of a way are read, and their trail.
  struct Scan {
    std::uint32_t used = 0;
    std::uint32_t trail = 0;
  };
  Scan& scanned(std::uint32_t node, std::uint32_t way) {
    renew();
    const std::size_t at = way ? 2 * way - 1 : 2 * (node - stacks.base());
    if (at >= _scans.size()) _scans.resize(at + 1);
    return _scans[at];
  }
  // Adds the tokens of a node to `trail`. One not elected or not scanned goes
  // to `_need`.
  bool follow(std::uint32_t node, std::uint32_t& trail) {
    if (node < stacks.base() || !apart(stacks.parent(node), read(node)))
      return true;
    const auto way = stacks.ways(node);
    const auto& made = stacks.way(node, way);
    Scan& known = scanned(node, way);
    if (made.production == kNoProduction) {
      if (known.used == 0) {
        known.used = 1;
        if (const Token token = stacks.stand(node).token(text.src); token.end) {
          const TextOffset place = token.begin(),
                           end = static_cast<TextOffset>(token.end - text.src);
          if (end > place)
            known.trail = interned({place, 0, end, text.rank(token)});
        }
      }
    } else if (stacks.next_way(way) != kNoStack || known.used < made.count) {
      _need = node;
      return false;
    }
    trail = joined(trail, known.trail);
    return true;
  }
  // Reads the children of a way, up to one that goes to `_need`.
  bool scan(std::uint32_t node, std::uint32_t way) {
    const auto nodes = stacks.kids(stacks.way(node, way));
    Scan at = scanned(node, way);
    while (at.used < nodes.size() &&
           follow(nodes[nodes.size() - at.used - 1], at.trail))
      ++at.used;
    scanned(node, way) = at;
    return at.used == nodes.size();
  }
  // The trail of the stack over `under` up to `top`.
  std::uint32_t above(std::uint32_t under, std::uint32_t top) {
    std::vector<std::uint32_t> path;
    for (; top != under; top = stacks.parent(top)) path.push_back(top);
    std::uint32_t trail = 0;
    for (const auto node : path | std::views::reverse)
      while (!follow(node, trail)) elected(_need);
    return trail;
  }

  // The elected way of `node`, from its outermost production. A node with
  // several ways still is asked for.
  Cursor cursor(std::uint32_t node, std::uint32_t way = kNoStack) {
    if (way == kNoStack) {
      way = stacks.ways(node);
      if (way != kNoStack && stacks.next_way(way) != kNoStack) _need = node;
    }
    if (way != kNoStack) return under(node, way, stacks.way(node, way).units);
    const bool frame = node != kNoStack && node < stacks.base();
    return {node, way, 0, 0,
            frame && t.madeBy ? t.madeBy[stacks.state(node)] : 0};
  }
  // A way from the outermost production its goto crossed over the last of its
  // first `units` units.
  Cursor under(std::uint32_t node, std::uint32_t way, std::uint16_t units) {
    return {node, way, 0, units,
            stacks.hops(t, _hops, node,
                        stacks.reduced(stacks.way(node, way), units))};
  }
  // Two ways of a node, past the units both end with over the same symbol. Only
  // a unit that omits symbols can be over two.
  Comparison parted(std::uint32_t node, std::uint32_t left,
                    std::uint32_t right) {
    const Derivation &a = stacks.way(node, left), &b = stacks.way(node, right);
    std::uint16_t x = a.units, y = b.units;
    const auto over = [&](std::uint32_t way, std::uint16_t units) {
      return symbol(under(node, way, units - 1));
    };
    while (x != 0 && y != 0 && stacks.reduced(a, x) == stacks.reduced(b, y) &&
           (t.productionSize(stacks.reduced(a, x)) == 1 ||
            over(left, x) == over(right, y)))
      --x, --y;
    Comparison ways{under(node, left, x), under(node, right, y)};
    if (ways.left.list == ways.right.list && crossed(ways.left))
      ways.left.level = ways.right.level = t.unitWord[ways.left.list];
    return ways;
  }
  // Whether the production of `c` is one its goto crossed. The last a frame
  // tells is none: its children are gone.
  [[nodiscard]] bool crossed(const Cursor& c) const {
    return c.list != 0 &&
           c.level + (c.way == kNoStack ? 1u : 0u) < t.unitWord[c.list];
  }
  [[nodiscard]] bool unit(const Cursor& c) const {
    return c.units != 0 || crossed(c);
  }
  // What the unit `c` stands on was reduced over.
  Cursor inner(Cursor c) {
    if (!crossed(c)) return under(c.node, c.way, c.units - 1);
    ++c.level;
    return c;
  }
  [[nodiscard]] CURSIV_ALWAYS_INLINE std::uint32_t production(
      const Cursor& c) const {
    if (c.list != 0 && c.level < t.unitWord[c.list])
      return t.unitProduction(c.list, c.level);
    return c.way == kNoStack
               ? c.passed
               : stacks.reduced(stacks.way(c.node, c.way), c.units);
  }
  // The symbol `c` was read as: a nonterminal, or the terminal of its token.
  [[nodiscard]] std::uint32_t symbol(const Cursor& c) const {
    const auto p = production(c);
    return p == kNoProduction ? stacks.stand(c.node).token(text.src).terminal()
                              : t.productionSymbol[p];
  }
  // A child as `children` gives it, with its elected way.
  Cursor settled(const Cursor& c) {
    return c.way == kNoStack && c.passed == kNoProduction && c.list == 0
               ? cursor(c.node)
               : c;
  }
  // Read children from right to left. A frame, or what a unit was reduced
  // over, belongs to the last matching symbol. An omitted symbol ends at the
  // frame below it.
  auto children(const Cursor& c, std::uint32_t p) {
    Cursor inner{};
    std::uint32_t read = 0;
    std::span<const std::uint32_t> nodes;
    std::uint32_t base = c.node;
    if (unit(c)) {
      inner = this->inner(c);
      read = symbol(inner);
      base = stacks.parent(c.node);
    } else if (c.way != kNoStack) {
      nodes = stacks.kids(stacks.way(c.node, c.way));
      base = stacks.parent(nodes.empty() ? c.node : nodes.back());
    }
    return [this, inner, read, nodes, base,
            from = t.symbolAt[p]](std::size_t i) mutable -> Cursor {
      if (inner.node != kNoStack) {
        if (i == 0 || read == t.symbolWord[from + i] >> 32)
          return std::exchange(inner, {});
        return {inner.node, kNoStack,
                0,          0,
                0,          static_cast<std::uint32_t>(t.symbolWord[from + i])};
      }
      if (!nodes.empty()) {
        const auto node = nodes.front();
        if (nodes.size() == i + 1 ||
            t.enteredBy[stacks.state(node)] == t.symbolWord[from + i] >> 32) {
          nodes = nodes.subspan(1);
          return {node};
        }
      }
      return {nodes.empty() ? base : nodes.front(),
              kNoStack,
              0,
              0,
              0,
              static_cast<std::uint32_t>(t.symbolWord[from + i])};
    };
  }
  // Where the text of a node ends: a frame's is read before the readings begin.
  [[nodiscard]] TextOffset end_of(std::uint32_t node) const {
    return node != kNoStack && node >= stacks.base() ? stacks.end(node)
                                                     : _origin;
  }
  // The first child of a nonempty production, a symbol passed where none
  // read it.
  Cursor first(const Cursor& c) {
    throwIfCancelled(stop);
    const auto p = production(c);
    if (unit(c)) {
      if (t.productionSize(p) == 1) return inner(c);
    } else if (const auto nodes = stacks.kids(stacks.way(c.node, c.way));
               nodes.size() == t.productionSize(p)) {
      return cursor(nodes.back());
    }
    auto next = children(c, p);
    for (auto i = t.productionSize(p); i > 1;) next(--i);
    return settled(next(0));
  }
  // The length and base of a fold with a single derivation: a node and its
  // level, or a symbol passed. `to` is a node further down the fold, chosen so
  // that few such steps reach any turn.
  struct Fold {
    std::uint32_t revision = 0;
    std::uint32_t count = 0;
    std::uint32_t to = kNoStack;
    Cursor base;
  };
  // Whether `c` is a whole node of one derivation, whose fold may be kept.
  [[nodiscard]] bool keeps(const Cursor& c) const {
    return c.way != kNoStack && c.level == 0 &&
           c.units == stacks.way(c.node, c.way).units &&
           stacks.next_way(c.way) == kNoStack && stacks.ways(c.node) == c.way;
  }
  // The fold kept of a whole node, or null.
  [[nodiscard]] const Fold* kept(std::uint32_t node) {
    const Fold* known = _folds.find(node);
    return known && (known->revision == kNoStack ||
                     known->revision == stacks.revision())
               ? known
               : nullptr;
  }
  // Count only the recursive steps. A base needs no cache entry.
  std::pair<std::size_t, Cursor> turns(Cursor c, std::uint32_t p) {
    std::size_t count = 0;
    std::uint32_t under = kNoStack;
    _counted.clear();
    for (; c.way != kNoStack && _need == kNoStack && p != kNoProduction &&
           (t.productionOrder[p] & (Tables::kTurn | Tables::kReadsPrefix)) ==
               Tables::kTurn;
         p = production(c)) {
      if (keeps(c)) {
        if (const Fold* known = kept(c.node)) {
          count += known->count;
          under = c.node;
          c = known->base;
          break;
        }
        _counted.emplace_back(c.node, count);
      }
      ++count;
      c = first(c);
    }
    if (_need == kNoStack)
      for (const auto& [node, before] : _counted | std::views::reverse) {
        throwIfCancelled(stop);
        const Fold fold{
            node - stacks.base() < _frozen ? kNoStack : stacks.revision(),
            static_cast<std::uint32_t>(count - before), further(under), c};
        _folds.try_emplace(node, fold).first = fold;
        under = node;
      }
    return {count, c};
  }
  // How many turns the step to `to` skips. A fold that holds needs no check of
  // those under it.
  [[nodiscard]] std::uint32_t skipped(const Fold& fold) {
    return fold.to == kNoStack ? 0 : fold.count - _folds.find(fold.to)->count;
  }
  // Where the fold over the one of `node` steps to: past two equal skips, else
  // to `node`.
  [[nodiscard]] std::uint32_t further(std::uint32_t node) {
    if (node == kNoStack) return node;
    const Fold& near = *_folds.find(node);
    if (near.to == kNoStack) return node;
    const Fold& far = *_folds.find(near.to);
    return skipped(near) == skipped(far) ? far.to : node;
  }
  // The fold `steps` turns under `c`.
  Cursor down(Cursor c, std::size_t steps) {
    while (steps != 0) {
      const Fold* known = keeps(c) ? kept(c.node) : nullptr;
      const std::uint32_t skip = known ? skipped(*known) : 0;
      const bool skips = skip != 0 && skip <= steps;
      steps -= skips ? skip : 1;
      c = skips ? cursor(known->to) : first(c);
    }
    return c;
  }

  // Whether `a`, preferred to `b`, is or may be the fold of `b` gone on by
  // turns that one over `b` could be compared to.
  bool goes_on(std::uint32_t a, std::uint32_t b) {
    const Cursor x = cursor(a), y = cursor(b);
    const auto p = production(x);
    if (p == kNoProduction || (t.productionOrder[p] & Tables::kBeforeRule) == 0)
      return false;
    const auto further = turns(x, p).first,
               count = turns(y, production(y)).first;
    const bool on = further > count && down(x, further - count) == y;
    return on || _need != kNoStack;
  }

  // Compare the pending siblings above this ballot's base, resuming at the
  // first unresolved child after its own ballot elects a way.
  int order(std::size_t base) {
    _need = kNoStack;
    renew();
    while (_remaining.size() > base) {
      throwIfCancelled(stop);
      const auto item = _remaining.back();
      int rank = item.rank;
      if (rank == 0) {
        _remaining.pop_back();
        const auto pending = _remaining.size();
        const auto x = settled(item.left);
        const auto y = settled(item.right);
        rank = _need == kNoStack ? compare(x, y, item.turn) : 0;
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

  int compare(Cursor x, Cursor y, bool folded) {
    for (;;) {
      if (x == y) return 0;
      // A frame is known by the one production that makes its symbol, if any.
      auto px = production(x);
      auto py = production(y);
      const bool frame = (x.way == kNoStack && px == kNoProduction) ||
                         (y.way == kNoStack && py == kNoProduction);
      if (!folded &&
          (frame || (px != kNoProduction &&
                     (t.productionOrder[px] &
                      (Tables::kTurn | Tables::kLeftRecursive)) != 0))) {
        // A left recursion reads as its fold: its base, then each turn, tells.
        // Where all that both hold tie, the fold that goes on is preferred.
        const TextOffset endX = end_of(x.node), endY = end_of(y.node);
        const bool apart =
            !frame && endX != endY &&
            ((t.productionOrder[px] |
              (py == kNoProduction ? 0 : t.productionOrder[py])) &
             Tables::kLeftRecursive) != 0;
        if (apart)
          if (const int* known = _verdicts.find({x, y})) return *known;
        const auto [countX, baseX] = turns(x, px);
        const auto [countY, baseY] = turns(y, py);
        if (_need != kNoStack) return 0;
        const auto common = std::min(countX, countY);
        const bool further = countX != countY ? countX > countY : endX > endY;
        const int rank = further ? -1 : 1;
        const std::pair whole(x, y);
        // Where one side is at its base, counting already found the other's.
        if (common == 0) {
          x = baseX;
          y = baseY;
        } else {
          x = down(x, countX - common);
          y = down(y, countY - common);
        }
        if (x == y) return rank;
        if (apart)
          _remaining.push_back({whole.first, whole.second, false, rank});
        for (auto rest = common; rest != 0; --rest) {
          const Cursor a = first(x), b = first(y);
          if (a == b) break;
          _remaining.push_back({x, y, true});
          x = a;
          y = b;
        }
        // Bases that read their prefixes compare those afresh, then the rest.
        if (countX) px = production(x);
        if (countY) py = production(y);
        if (x.way != kNoStack && y.way != kNoStack && px != kNoProduction &&
            py != kNoProduction &&
            (t.productionOrder[px] & t.productionOrder[py] &
             Tables::kReadsPrefix) != 0) {
          _remaining.push_back({x, y, true});
          x = first(x);
          y = first(y);
          if (_need != kNoStack) return 0;
          continue;
        }
        folded = true;
      }
      if (px == kNoProduction || py == kNoProduction) return 0;
      // Equally ranked copies of one shape compare their children's choices.
      if (t.productionOrder[px] != t.productionOrder[py])
        return t.productionOrder[px] < t.productionOrder[py] ? -1 : 1;
      const bool skipFirst = folded && (t.productionOrder[px] & Tables::kTurn);
      const bool unitX = unit(x), unitY = unit(y);
      // A frame keeps no children.
      if ((x.way == kNoStack && x.passed == kNoProduction && !unitX) ||
          (y.way == kNoStack && y.passed == kNoProduction && !unitY))
        return 0;
      if (unitX && unitY && t.productionSize(px) == 1) {
        if (skipFirst) return 0;
        throwIfCancelled(stop);
        x = inner(x);
        y = inner(y);
        folded = false;
        continue;
      }
      // Compare the leftmost child first; two symbols passed alike tie.
      auto left = children(x, px), right = children(y, py);
      for (auto i = t.productionSize(px); i-- > skipFirst;) {
        const Cursor a = left(i), b = right(i);
        if (a.passed != b.passed || (a.passed == kNoProduction && a != b))
          _remaining.push_back({a, b});
      }
      return 0;
    }
  }

  const Tables& t;
  const Machine& text;
  Cactus& stacks;
  const CancellationToken& stop;
  TextOffset _origin = 0;
  // The places readings took different tokens from, ascending, and the work
  // list of the walks.
  std::vector<TextOffset> _apart;
  std::vector<std::uint32_t> _open;
  // A suspended election keeps its comparisons above this offset.
  std::uint32_t _need = kNoStack;
  struct Ballot {
    std::uint32_t node, best, other;
    std::size_t base;
  };
  std::vector<Ballot> _waiting;
  std::vector<Comparison> _remaining;
  // Ranks of folds that end apart.
  struct Folds {
    Cursor x, y;
    bool operator==(const Folds&) const = default;
    struct Hash {
      std::size_t operator()(const Folds& f) const {
        const auto key = [](Cursor c) {
          return (((c.node * 16777619u) ^ c.way) * 16777619u ^
                  (std::uint32_t{c.units} << 16 | c.level)) *
                     16777619u ^
                 c.passed;
        };
        return (key(f.x) * 16777619u) ^ key(f.y);
      }
    };
  };
  StampedMap<Folds, int, Folds::Hash> _verdicts;
  std::uint32_t _revision = 0;
  Tables::HopCache _hops{};
  // The kept folds by node, and the nodes to keep one of when the walk reaches
  // its base, with the turns above each.
  std::size_t _frozen = 0;
  StampedMap<std::uint32_t, Fold> _folds;
  std::vector<std::pair<std::uint32_t, std::size_t>> _counted;
  // The trails, and the ways scanned since the forest last gained one.
  std::vector<Trail> _trails;
  StampedMap<Trail, std::uint32_t, Trail::Hash> _trailOf;
  std::vector<Scan> _scans;
};

}  // namespace

struct Machine::Lookahead {
  explicit Lookahead(const Machine& text) : election(text, stacks) {
    // Room for the readings of a common split, taken at once.
    live.reserve(8);
    next.reserve(8);
    routes.entries.reserve(8);
  }

  Cactus stacks;
  Memo memo;
  Election election;
  std::vector<Ahead> live, next;
  // The ways down the stack.
  Routes routes;
  StampedMap<TextOffset, Token> others;
  // The splits that wait, a heap with the one whose token comes first on top.
  std::vector<Waiting> waiting;
  // The stacks a split still is asked of.
  std::vector<std::uint32_t> ways;
  // Recent refusals and the stack nodes visited to find their shared plan.
  std::array<std::vector<Ahead::Trace>, kValidateShifts> falls;
  std::vector<std::uint32_t> stood;
  std::vector<bool> walked;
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
                                  const Explorer& x) {
  Routes& routes = *x.options.routes;
  auto* search = x.text.lookahead;
  if (_groupRest == 0 && _group.size() > 1 && search &&
      &search->stacks == this) {
    // The last pop exposed equal states. One of two single parents over the
    // same stack is enough where the order tells already.
    auto keep = _group.begin();
    for (auto next = keep + 1; next != _group.end(); ++next) {
      const auto a = keep->under, b = next->under;
      if (a >= _base && b >= _base && this->parent(a) == this->parent(b) &&
          ((_nodes[a - _base].tag | _nodes[b - _base].tag) &
           (kStands | kWith)) == 0) {
        if (const int rank = search->election.twins(a, b); rank != 0) {
          if (rank > 0) *keep = *next;
          continue;
        }
      }
      *++keep = *next;
    }
    _group.erase(keep + 1, _group.end());
  }
  // Each member costs a step of its own.
  x.text.explored += _group.size();
  const auto prefix = made.count - _groupRest - 1;
  const Pushed all = push(state, parent, place, heldHead, heldEnd, made);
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
    push(state, member.under, place, heldHead, heldEnd, made, group);
  }
  _group.clear();
  return all;
}

const char* resolve(Machine& text, std::span<const Frame> stack,
                    std::span<const std::uint32_t> above, const char* at,
                    Token tok, Indented indented, Arms arms,
                    std::vector<std::uint32_t>& plan, std::uint64_t work,
                    bool brief) {
  const Machine::WholeText whole(text);
  if (text.lookahead == nullptr) text.lookahead = new Machine::Lookahead(text);
  auto& [stacks, memo, election, live, next, routes, others, waiting, ways,
         falls, stood, walked, furthest] = *text.lookahead;
  stacks.clear(stack, above);
  const std::uint32_t top = stacks.base() - 1;
  Followed tried{arms.first, arms.end(), false};
  if (arms.rereads) {
    tried = followed(text, stacks, {top, 0, at, tok, indented}, arms, &plan);
    if (tried.single()) {
      if (tried.fallback) plan.assign(1, tried.begin);
      return nullptr;
    }
    plan.clear();
    stacks.round();
  }
  // Swapping the buffers preserves the last survivor if every reading joins.
  const Ahead* left = nullptr;
  Ahead::Trace rejected{kNoStack, kNoStack};
  // Whether the latest reading, and the one that got furthest, was refused
  // where the text ends.
  bool caret = false, atCaret = false;
  // due counts the real shifts left until the latest refusal expires.
  std::size_t round = 0;
  std::uint8_t due = 0;
  // Until the readings catch up, only starts beyond the first need the table.
  std::size_t shifts = 0;
  TextOffset start = 0;
  Token took{};
  live.clear();
  waiting.clear();
  others.clear();
  routes.entries.clear();
  election.clear(static_cast<TextOffset>(at - text.src));
  for (std::uint32_t arm = tried.begin; arm != tried.end; ++arm)
    live.emplace_back(Reading{top, arm, at, tok, indented},
                      stacks.choose(arm, kNoStack));
  for (auto& group : falls) group.clear();
  Explorer x(text, stacks, {}, {.routes = &routes});
  Waiting split;
  const char* back = at;
  const auto explored = text.explored;
  // A fallback reads a token after the one it stands for: taken in the order of
  // the text, the splits that wait find nearly all the stacks they share. Of
  // the answers of one, the last counts.
  const auto later = [&](const Waiting& a, const Waiting& b) {
    const auto place = [&](const Waiting& w) {
      return std::tuple(w.tok.begin(), text.end - w.tok.end, text.rank(w.tok));
    };
    const auto order = place(a) <=> place(b);
    return order != 0 ? order > 0 : a.made < b.made;
  };
  for (;;) {
    // Only readings at the earliest position take a token this round.
    next.clear();
    bool accepted = false;
    bool apart = false;
    // Prefer a refusal at the caret, then the one furthest into the text.
    const char* fallen = nullptr;
    for (std::size_t read = 0; read != live.size() || !waiting.empty();) {
      // Whether a split that waited is read on with its fallbacks.
      bool waited = read == live.size();
      if (waited) {
        std::ranges::pop_heap(waiting, later);
        split = waiting.back();
        waiting.pop_back();
      }
      const Ahead& from = waited ? split : live[read++];
      if (waited) {
        if (stacks.whole(from.node)) continue;
        x.arms = split.arms;
        stacks.close(from.node);
      } else if (from.done || from.at != back) {
        next.emplace_back(from).stepped = false;
        apart = true;
        continue;
      } else if (brief && next.empty() && read == live.size() &&
                 waiting.empty() && !stacks.forks(from.node)) {
        // The others all fell: this one is taken unread.
        election.plan(from.trace(), plan);
        return back;
      }
      routes.pins.clear();
      x.reading() = from.reading();
      x.arm = from.arm;
      x.invented = from.invented;
      Routes::Again again{};
      const auto reads = text.endReads;
      caret = false;
      for (;;) {
        throwIfCancelled(text.stop);
        if (text.explored - explored >= work) [[unlikely]]
          return nullptr;
        x.events = 0;
        const Exit exit = waited ? Exit::split : step_down(x, again);
        Followed onward{};
        if (exit == Exit::split &&
            (x.arms.rereads == 0 || !stacks.whole(x.node))) {
          // Stacks may still join: only the ordinary arms go on.
          again = {.pin = routes.save(stacks)};
          onward = followed(x.arms, true);
          if (x.arms.rereads != 0) {
            const Followed told = followed(text, stacks, x, x.arms);
            waiting.push_back({{x.reading(), x.arm, x.invented},
                               x.arms,
                               told,
                               stacks.size()});
            std::ranges::push_heap(waiting, later);
            if (told.fallback) onward.end = onward.begin;
            stacks.asked(x.node);
          }
        } else if (exit == Exit::split) {
          // Stacks that answer otherwise each go on by themselves.
          again = {};
          for (ways.assign(1, x.node);;) {
            x.node = ways.back();
            ways.pop_back();
            onward = waited && x.node == split.node
                         ? split.told
                         : followed(text, stacks, x, x.arms);
            if (onward.apart != kNoStack) {
              const auto part = [&](std::uint32_t member) {
                ways.push_back(stacks.alone(x.node, member));
              };
              part(onward.apart);
              stacks.others(onward.apart, part);
              continue;
            }
            // The ordinary arms of a split that waited went on already.
            if (waited && !onward.fallback) onward.end = onward.begin;
            if (ways.empty()) break;
            if (onward.begin == onward.end) continue;
            x.resume = onward.begin;
            routes.entries.emplace_back(x.reading(), x.arm, x.invented, again,
                                        onward.end);
          }
          waited = false;
        }
        if (exit == Exit::refused) {
          const auto& trace = falls[round].emplace_back(x.node, x.arm);
          due = kValidateShifts;
          // A word no state reads has the terminal of a cut text's end.
          caret =
              x.tok.terminal() == text.ended &&
              (text.endReads != reads ||
               x.tok.begin() == static_cast<TextOffset>(text.cut - text.src));
          if (!fallen || (caret != atCaret ? caret : x.at > fallen)) {
            rejected = trace;
            atCaret = caret;
            fallen = x.at;
          }
        } else if (exit == Exit::split && onward.begin != onward.end) {
          x.resume = onward.begin + 1;
          if (x.resume < onward.end)
            routes.entries.emplace_back(x.reading(), x.arm, x.invented, again,
                                        onward.end);
          x.resume = onward.begin;
          x.arm = stacks.choose(x.resume, x.arm);
          continue;
        } else if (exit == Exit::shifted || exit == Exit::accepted) {
          auto& r = next.emplace_back(x.reading(), x.arm, x.invented,
                                      exit == Exit::accepted);
          const Token taken = x.taken;
          if (r.done)
            accepted = apart = true;
          else if (const auto begin = taken.begin();
                   taken.end != text.src + begin) {
            if (took.end && took.end != taken.end) apart = true;
            r.stepped = taken.terminal() != text.t.indentTerminal;
            Token& place = took.end && start != begin
                               ? others.try_emplace(begin, {}).first
                               : took;
            if (!place.end) {
              if (!took.end) start = begin;
              place = taken;
              shifts += r.stepped;
            } else if (place.end != taken.end ||
                       (place.head != taken.head &&
                        text.rank(place) != text.rank(taken))) {
              election.readApart(begin);
            }
          } else
            apart = true;
        }
        if (routes.entries.empty()) break;
        auto& branch = routes.entries.back();
        x.reading() = branch.reading;
        x.arm = branch.arm;
        x.invented = branch.invented;
        again = branch.again;
        if (branch.armEnd != 0) {
          x.arm = stacks.choose(x.resume, x.arm);
          if (++branch.reading.resume < branch.armEnd) continue;
        }
        routes.entries.pop_back();
      }
    }
    live.swap(next);
    stacks.round();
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
      if (fallen) left = nullptr;
      break;
    }
    left = &live.front();
    if (due != 0 && left->stepped) {
      if (++round == falls.size()) round = 0;
      falls[round].clear();
      --due;
    }
    if (live.size() == 1 &&
        (left->done || ((brief || due == 0) && !stacks.forks(left->node))))
      break;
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
    if (!accepted) election.freeze(live.size() == 1);
  }
  election.plan(left ? left->trace() : rejected, plan);
  if (live.empty()) {
    if (stacks.memo != nullptr) stacks.memo->lose();
    if (text.ended != kEndOfInput && (left ? caret : atCaret)) {
      text.forked = std::min(text.forked, tok.begin());
    } else {
      if (above.empty()) {
        furthest.plan.assign(plan.begin(), plan.end());
        furthest.at = at;
        furthest.tok = tok;
        furthest.depth = stack.size();
        furthest.shifts = shifts;
      }
      // Leave recovery at the last choice shared by the recently refused
      // readings, and by the readings each stood for.
      walked.assign(stacks.size(), false);
      Election::Compared compared;
      const auto stands = [&](std::uint32_t other) {
        plan.resize(std::min(
            plan.size(), election.shared({other, kNoStack}, plan, compared)));
        stood.push_back(other);
      };
      std::ranges::sort(election.dropped);
      for (std::size_t i = 1; i <= falls.size(); ++i)
        for (const Ahead::Trace& fallen : falls[(round + i) % falls.size()]) {
          if (plan.empty()) break;
          plan.resize(
              std::min(plan.size(), election.shared(fallen, plan, compared)));
          stood.assign(1, fallen.node);
          while (!stood.empty() && !plan.empty()) {
            std::uint32_t node = stood.back();
            stood.pop_back();
            for (; node != kNoStack && node >= stacks.base() &&
                   !walked[node - stacks.base()];
                 node = stacks.parent(node)) {
              walked[node - stacks.base()] = true;
              stacks.others(node, stands);
              for (const auto& [kept, other] : std::ranges::equal_range(
                       election.dropped, node, {},
                       &std::pair<std::uint32_t, std::uint32_t>::first))
                stands(other);
            }
          }
        }
    }
  }
  return live.empty() || left->done || due == 0 ? nullptr : left->at;
}

// What the conditions of a text found: per stack of states and place, whether
// the text read on from there makes its condition hold. It serves one end of
// text.
struct Machine::Conditions {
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
      std::uint64_t key =
          (std::uint64_t{p.indented.level} << 32 | p.stateOrNode) *
          0x9E3779B97F4A7C15ull;
      key ^= p.token ^ (std::uint64_t{p.indented.bracket} << 48) ^
             (std::uint64_t{p.end} << 32 | p.from);
      return std::rotl(key * 0xC2B2AE3D27D4EB4Full, 32);
    }
  };
  // What a reading passed, the last in `trail`, and the tokens it read.
  struct Along {
    std::uint32_t trail = kNoStack;
    std::uint32_t tokens = 0;
  };
  struct Asked {
    PredicateResult* result;
    std::size_t first;
    std::uint64_t observedFrom;
    Token next;
  };
  struct Suffix {
    Place place;
    std::uint32_t prior;
    std::uint64_t observedFrom;
  };
  std::vector<Suffix> trail;
  Walk<Along> walk;
  std::vector<Asked> asked;
  Cactus stacks;
  std::unordered_map<Place, PredicateResult, Hash> found;
  // The first unresolved request of a step. Entries stay in place as the table
  // grows.
  decltype(found)::value_type* wanted = nullptr;
};

void Machine::read_to(const char* to, std::uint16_t ending) {
  if (end != to) mark = watchedTo = stop.stop_possible() ? src : to;
  end = cut = to;
  ended = ending;
  blankLine = nullptr;
  walked = {};
  again = {};
  if (lookahead) {
    lookahead->furthest.plan.clear();
    lookahead->memo.clear();
  }
  failedTo = 0;
  stretches.erase(stretches.begin(),
                  stretches.lower_bound(std::uint64_t{kNoToken} << 48));
  if (matchings) matches() = MatchCache{};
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
  // Each question owns the alternatives above its stack boundary.
  // Its initial false answer breaks cycles until an alternative succeeds.
  auto& open = kept.walk.open;
  auto& asked = kept.asked;
  auto& trail = kept.trail;
  trail.clear();
  kept.walk.clear();
  const WholeText whole(*this);
  // Synthetic and replaced tokens keep their identity; lexical tokens are
  // read in the mode of the first state that reads one. A line end some trivia
  // carries is read from there.
  const auto ask = [&] {
    auto& [at, result] = *std::exchange(kept.wanted, nullptr);
    const auto s = at.stateOrNode;
    const auto before = endReads;
    const Token next{src + at.end, at.token};
    asked.push_back({&result, open.size(), before, next});
    Token first = next;
    auto resume = 2 * s + 1;
    if ((first.head & kReplaced) == 0 &&
        (first.terminal() == kEndOfInput ||
         (first.terminal() != t.indentTerminal &&
          first.terminal() != t.dedentTerminal))) {
      if (const auto mode = t.stateMode[s];
          mode == kNoToken || (first.head & (Token::kCR | Token::kLF)) != 0) {
        first = {};
        --resume;
      } else {
        first = observed(t.modes[mode].read(*this, src + next.begin(), mode));
      }
    }
    const auto node = stacks.intern(s, kNoStack);
    open.push_back({{node, resume, src + at.from, first, at.indented}, {}});
  };
  ask();
  for (;;) {
    auto& a = asked.back();
    bool holds = false;
    throwIfCancelled(stop);
    if (open.size() > a.first) {
      auto& o = open.back();
      const Reading& r = o.reading;
      auto [link, tokens] = o.context;
      // After a shift, what follows is told by its states and its place.
      std::optional<bool> told;
      if (tokens >= kAskedAfter && r.resume == 2 * stacks.state(r.node)) {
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
      if (!told.has_value()) {
        Explorer x(*this, stacks, r);
        const Exit exit = x.step();
        observed(exit == Exit::shifted ? x.taken : x.tok);
        Followed arms{};
        if (exit == Exit::split && kept.wanted == nullptr)
          arms = followed(*this, stacks, x, x.arms);
        if (kept.wanted != nullptr) {
          ask();
          continue;
        }
        // The first token reads the whole next one.
        if (exit == Exit::shifted &&
            (x.taken.begin() != a.next.begin() || x.taken.end >= a.next.end)) {
          o = {x.reading(), {link, tokens + 1}};
          continue;
        }
        if (exit == Exit::split || exit == Exit::joined) {
          open.pop_back();
          if (exit == Exit::split &&
              kept.walk.first(x, reinterpret_cast<std::uintptr_t>(a.result)))
            kept.walk.branch(x, arms, {kNoStack, tokens});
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
    if (asked.empty()) return holds;
  }
}

// The only arm the readers of look `first` and of the steps past it leave.
static Prediction predict_prefix(Machine& m, const PrefixTable& table,
                                 std::uint32_t first) {
  const PrefixLook* look = table.looks + first;
  for (const char* at = m.tok.end;;) {
    std::uint32_t chosen = kNoStack;
    const char* through = at;
    Token next{}, shifted{};
    // Whether several arms read on, and whether two readings read two tokens.
    bool several = false, apart = false;
    for (const PrefixArm& arm :
         std::span(table.arms + look->arms, look->count)) {
      if (arm.mode != kSameMode) {
        next = m.t.modes[arm.mode].read(m, at, arm.mode);
        through = std::max(through, next.end);
      }
      const unsigned shifts =
          table.shifts[arm.shifts * table.shiftBytes + next.terminal() / 4] >>
              (next.terminal() % 4 * 2) &
          3;
      if (shifts == 0) continue;
      if (arm.terminal != kNoToken && !m.takes(m.tok, arm.terminal)) continue;
      if (shifts == 1) return {};
      if (chosen != kNoStack) {
        several = several || chosen != arm.arm;
        apart = apart || next.end != shifted.end || next.head != shifted.head;
      }
      chosen = arm.arm;
      shifted = next;
    }
    if (chosen == kNoStack) return {};
    if (!several)
      return {m.arms.first + chosen, static_cast<TextOffset>(through - m.src)};
    if (apart) return {};
    const std::span steps(table.steps + look->steps, look->stepCount);
    const auto step = std::ranges::lower_bound(steps, shifted.terminal(), {},
                                               &PrefixStep::terminal);
    if (step == steps.end() || step->terminal != shifted.terminal()) return {};
    throwIfCancelled(m.stop);
    look = table.looks + step->look;
    at = shifted.end;
  }
}

Prediction predict_arm(Machine& m, const PrefixTable& table, std::uint32_t way,
                       std::uint32_t alive) {
  if (m.ended != kEndOfInput || m.tok.end == m.src + m.tok.begin()) return {};
  const auto told = [&](std::uint32_t arm) -> Prediction {
    return {m.arms.first + arm, static_cast<TextOffset>(m.tok.end - m.src)};
  };
  if (std::has_single_bit(alive))
    return told(static_cast<std::uint32_t>(std::countr_zero(alive)));
  if (way == 0) return {};
  PrefixPlan plan{way - 1, kPlanWay};
  while (plan.kind == kPlanWay) {
    const PrefixWay& at = table.ways[plan.code];
    if (static_cast<std::size_t>(m.top - m.frames) <= at.depth) return {};
    plan = at.fallback;
    if (at.count == 0) continue;
    const std::span states(table.states + at.contexts, at.count);
    const std::uint32_t state =
        m.top[-static_cast<std::ptrdiff_t>(at.depth) - 1].state;
    const auto found = std::ranges::lower_bound(states, state);
    if (found != states.end() && *found == state)
      plan = table.plans[at.contexts + (found - states.begin())];
  }
  if (plan.kind == kPlanLook) return predict_prefix(m, table, plan.code);
  if (plan.kind != kPlanArm) return {};
  return told(plan.code);
}

// The arm the rest of the plan names at the split the machine stopped at; none
// where it names no arm of it, and the plan is over.
static std::uint32_t planned_arm(Machine& m) {
  if (m.planned != m.plan.size() && m.arms.has(m.plan[m.planned]))
    return m.plan[m.planned++];
  m.plan.clear();
  m.planned = 0;
  return kNoStack;
}

std::uint32_t arm(Machine& m) {
  if (const auto next = planned_arm(m); next != kNoStack) return next;
  resolve(m, {m.frames, m.top}, {}, m.at, m.tok, m.indented, m.arms, m.plan);
  return planned_arm(m);
}

bool follow_furthest(Machine& m) {
  if (m.lookahead == nullptr) return false;
  auto& f = m.lookahead->furthest;
  if (f.plan.empty() || f.at != m.at || f.tok.end != m.tok.end ||
      f.tok.head != m.tok.head ||
      f.depth != static_cast<std::size_t>(m.top - m.frames) ||
      f.shifts < kValidateShifts || !m.arms.has(f.plan.front()))
    return false;
  m.plan.swap(f.plan);
  m.planned = 0;
  f.plan.clear();
  return true;
}

bool takes(Machine& text, Cactus& stacks, const Reading& from,
           std::uint32_t first, std::uint32_t count, std::uint16_t terminal,
           Token* shifted, std::vector<std::uint32_t>* plan,
           std::uint32_t* apart, std::uint32_t rereads) {
  // A query reads its arms in order, each under an id of its own, and walks
  // down the way each reading pins. `matched` and `refused` tell whether the
  // arm took the token on a stack and refused it on one of those readings
  // share, `apart` whether an arm did both.
  struct Query {
    Token token;
    std::uint16_t terminal;
    Reading from;
    std::uint32_t next, end;
    std::uint64_t id = 0;
    Walk<Routes::Again> walk{};
    Token found{};
    bool shared = false, matched = false, refused = false;
    bool taken = false, apart = false;
    [[nodiscard]] bool names() const { return terminal < kAnyToken; }
  };
  // A query that waits for whether the ordinary actions of `split` take its
  // token.
  struct Pending {
    Query parent;
    Explorer split;
    std::map<SplitSite, std::optional<bool>>::iterator answer;
  };
  Query q{from.tok, terminal, from, first, first + count};
  if (plan) plan->assign(1, first);
  // Whether the first reading still is the only one.
  bool alone = plan != nullptr;
  std::uint64_t ids = 0;
  // The first node met that stands for others.
  std::uint32_t fork = kNoStack;
  std::vector<Pending> pending;
  std::map<SplitSite, std::optional<bool>> answers;
  Routes routes;
  Explorer::Closure closure;
  const auto branch = [&](const Explorer& x, bool taken) {
    q.walk.branch(x, followed(x.arms, taken), {});
  };
  for (;;) {
    const bool empty = q.walk.open.empty();
    const bool found = q.matched && !q.names();
    // Whether the arm takes the token on each stack it met.
    bool whole = found && !(apart && q.shared && (q.refused || !empty));
    // What one stack refuses changes its reading only where a reread goes on.
    if (found && !whole && rereads != 0) {
      whole = !takes(text, stacks, from, first + count, rereads, kAnyToken);
      if (whole) apart = nullptr;
      rereads = 0;
    }
    q.taken |= q.matched;
    q.apart |= q.matched && q.refused;
    if (whole || (empty && q.next == q.end)) {
      const bool taken = q.taken;
      if (apart && !whole && q.apart) *apart = fork;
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
    if (empty) {
      q.id = ++ids;
      q.shared = q.matched = q.refused = false;
    }
    // Only ways that part can meet again.
    closure.context = q.id;
    Explorer x(text, stacks, empty ? q.from : q.walk.open.back().reading,
               {.routes = &routes,
                .closure = routes.pins.empty() ? nullptr : &closure,
                .keepShift = false});
    Routes::Again again;
    if (empty) {
      x.resume = q.next++;
    } else {
      again = q.walk.open.back().context;
      q.walk.open.pop_back();
    }
    const Exit exit = step_down(x, again);
    if (!routes.entries.empty()) {
      q.shared = true;
      if (fork == kNoStack)
        fork = routes.pins[routes.entries.front().again.pin].first;
    }
    for (const Routes::Entry& way : routes.entries)
      q.walk.open.push_back({way.reading, way.again});
    routes.entries.clear();
    const auto same = [&](Token tok) {
      return tok.end == q.token.end && tok.begin() == q.token.begin() &&
             ((tok.head ^ q.token.head) & (kReplaced | kMixedIndent)) == 0 &&
             text.rank(tok) == text.rank(q.token);
    };
    // A token the state has no action of its own for stands for each of its
    // terminals that reads it.
    const auto named = [&](std::uint16_t terminal) {
      if (x.taken.terminal() == terminal) return true;
      const Tables& t = text.t;
      const auto own = t.followOf[x.under()];
      return !t.inSet(own, x.taken.terminal()) && t.inSet(own, terminal) &&
             text.takes(x.taken, terminal);
    };
    // Each reading shifts the token it reads itself; of `terminal`, the
    // longest.
    if (!q.names()) {
      if (exit == Exit::accepted ||
          (exit == Exit::shifted && (q.terminal == kAnyToken || same(x.taken))))
        q.matched = true;
      else if (apart && q.shared &&
               (exit == Exit::shifted || exit == Exit::refused))
        q.refused = true;
    } else if (exit == Exit::shifted && x.taken.begin() == q.token.begin() &&
               named(q.terminal) &&
               (!q.found.end || x.taken.end > q.found.end)) {
      q.found = x.taken;
      q.matched = true;
    }
    if (exit != Exit::split || !q.walk.first(x, q.id)) {
      if (plan && !q.matched) plan->resize(1);
      alone = false;
      continue;
    }
    // On the token asked about, every action may take it, an implied token
    // before it or not. Otherwise a query of its own tells whether the
    // ordinary ones take the token held.
    const bool held = q.terminal == kNoToken && same(x.tok);
    alone = alone && held && x.arms.count == x.arms.rereads + 1;
    if (alone) plan->push_back(x.arms.first);
    if (!x.arms.rereads || held) {
      q.walk.branch(x, {x.arms.first, x.arms.end(), false}, {});
      continue;
    }
    const auto [answer, fresh] =
        answers.try_emplace(x.site(x.arms.first), std::nullopt);
    if (fresh) {
      pending.push_back({std::move(q), x, answer});
      q = {x.tok, kNoToken, x, x.arms.first, x.arms.fallbacks()};
    } else if (answer->second.has_value()) {
      branch(x, *answer->second);
    }
  }
}

Followed followed(Machine& text, Cactus& stacks, const Reading& from, Arms arms,
                  std::vector<std::uint32_t>* plan) {
  if (arms.rereads == 0) return followed(arms, true);
  std::uint32_t apart = kNoStack;
  Followed told = followed(
      arms, takes(text, stacks, from, arms.first, arms.count - arms.rereads,
                  kNoToken, nullptr, plan, &apart, arms.rereads));
  told.apart = apart;
  return told;
}

namespace {

CURSIV_NOINLINE Exit run_splits(Machine& m, FunctionRef<bool()> stops) {
  Exit exit = Exit::split;
  while (exit == Exit::split && !stops()) {
    const auto next = arm(m);
    if (next == kNoStack) return Exit::refused;
    m.resume = next;
    exit = m.t.drive(m);
  }
  return exit;
}

// The arm elected where nothing tells it, one reading left ending the election
// where it stands unless that is past `proven`. `owed` tells how far such
// elections went. Both are one past an offset, 0 for none.
std::uint32_t brief_arm(Machine& m, TextOffset proven, TextOffset& owed) {
  if (m.lookahead == nullptr) m.lookahead = new Machine::Lookahead(m);
  Memo& memo = m.lookahead->memo;
  Cactus& stacks = m.lookahead->stacks;
  TextOffset end = 0;
  if (!memo.recall(m, stacks, end)) {
    if (const char* const left =
            resolve(m, {m.frames, m.top}, {}, m.at, m.tok, m.indented, m.arms,
                    m.plan, ~std::uint64_t{0}, true))
      end = static_cast<TextOffset>(left - m.src) + 1;
    if (std::exchange(stacks.memo, nullptr) != nullptr) memo.keep(m.plan, end);
  }
  if (end > proven) {
    m.plan.clear();
    return arm(m);
  }
  owed = std::max(owed, end);
  return planned_arm(m);
}

// One past where the last `kValidateShifts` real tokens read begin, 0 for
// fewer: those with text of their own, blanks alone being an indent where the
// language has some.
TextOffset last_proof(const Machine& m) {
  const auto blank = [](char c) {
    return c == ' ' || c == '\t' || c == '\f' || c == '\v';
  };
  std::size_t left = kValidateShifts;
  for (NodeCount i = m.tape.records(); i != 0;) {
    const CstNode& node = m.tape.at(--i);
    if (node.subtreeSize == 1 && !node.isHidden() && node.begin != node.end &&
        (m.t.indentTerminal == 0 ||
         !std::all_of(m.src + node.begin, m.src + node.end, blank)) &&
        --left == 0)
      return node.begin + 1;
  }
  return 0;
}

// Reads the text to its end. One refused too soon after an election that ended
// on the last reading left is read again, this time to elect the reading the
// text follows furthest.
CURSIV_NOINLINE Exit run_whole(Machine& m) {
  TextOffset proven = ~TextOffset{0}, owed = 0;
  // The records there were where the token in hand alone last proved an arm: a
  // split met before another is written is elected.
  NodeCount told = kNoNode;
  for (Exit exit = Exit::split;;) {
    while (exit == Exit::split) {
      auto next = planned_arm(m);
      if (next == kNoStack && m.t.predict != nullptr &&
          m.tape.records() != told) {
        const auto [arm, through] = m.t.predict(m);
        if (arm != kNoStack && through < proven) {
          next = arm;
          owed = std::max(owed, through + 1);
          told = m.src + through == m.tok.end ? m.tape.records() : kNoNode;
        }
      }
      if (next == kNoStack) next = brief_arm(m, proven, owed);
      if (next != kNoStack) m.resume = next;
      exit = next == kNoStack ? Exit::refused : m.t.drive(m);
    }
    if (exit == Exit::accepted || proven != ~TextOffset{0}) return exit;
    proven = last_proof(m);
    if (owed <= proven) return exit;
    m.rewind({});
    exit = m.t.drive(m);
  }
}

}  // namespace

Exit run(Machine& m, bool whole, FunctionRef<bool()> stops) {
  const Exit exit = m.t.drive(m);
  if (exit != Exit::split) [[likely]]
    return exit;
  return whole ? run_whole(m) : run_splits(m, stops);
}

}  // namespace cursiv::engine
