// A reading of the text that writes no tree: the language's steps run over
// it as they run over the machine, one token at a time, its stack a path of
// a cactus that every reading of one search shares.
#pragma once

#include <algorithm>
#include <cstdint>
#include <span>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

#include "cursiv/engine/parser/Machine.hpp"
#include "cursiv/engine/parser/Tables.hpp"
#include "cursiv/utils/macros.hpp"

namespace cursiv::engine {

// A shifted token or a production reduced over the nodes from `kids` on,
// last read first, with the choices taken since its last derived node.
struct Derivation {
  std::uint32_t production = kNoProduction;
  std::uint32_t kids = 0;
  std::uint32_t arm = kNoStack;
  // The next way its node was made.
  std::uint32_t next = kNoStack;
};

struct Routes;

// Shared stacks, identified by one node. Between clears an instance either
// shares the stacks of the same states (`intern`), or keeps a node per state,
// parent, place and token in hand, with the ways readings made it (`push`).
// The nodes `push` made alike but for their parents stand together: readings
// stand on the first of them, which is the parent of what they push.
class Cactus {
 public:
  static constexpr TextOffset kNoHeldEnd = kNoStack;
  static_assert(kMaxDocument < kNoHeldEnd);

  // Where a reading stands as it makes a node: the text read past the tokens
  // of no text, how many of those it took, and its indentation.
  struct Place {
    TextOffset end = 0;
    TextOffset invented = 0;
    Indented indent{};
  };

  // Forgets every node. The frames of `stack`, then the states `above` it,
  // are then nodes too, each by its place: a reading stands on that stack
  // with none of its frames copied.
  void clear(std::span<const Frame> stack = {}, std::span<const std::uint32_t> above = {}) {
    forget(_slots, _slotBase, _nodes.size());
    forget(_front, _frontBase, _nodes.size());
    _waited.clear();
    _kept = 0;
    _nodes.clear();
    for (const auto slot : _indexed) _alternatives[slot].pair = 0;
    _indexed.clear();
    _pairs.clear();
    _ways.truncate(1);
    _choices.clear();
    _kids.clear();
    _joined = 0;
    _forks.clear();
    _late.clear();
    _seen.clear();
    _walkIndex.clear();
    _seenLinks.clear();
    _seenOf.clear();
    _group.clear();
    _parts = false;
    _revision = 0;
    _frames = stack.data();
    _framed = static_cast<std::uint32_t>(stack.size());
    _above.assign(above.begin(), above.end());
    _base = _framed + static_cast<std::uint32_t>(above.size());
    _fresh = _base;
  }
  // The first node that is no frame of the stack stood on.
  [[nodiscard]] std::uint32_t base() const { return _base; }
  // The frames of the stack stood on, up to frame `node`; none for kNoStack.
  // Asked of a stack with no states above its frames.
  [[nodiscard]] std::span<const Frame> frames(std::uint32_t node) const { return {_frames, node + 1}; }
  // How many nodes were made.
  [[nodiscard]] std::size_t size() const { return _nodes.size(); }
  [[nodiscard]] std::uint32_t state(std::uint32_t node) const {
    if (node >= _base) return _nodes[node - _base].state;
    return node < _framed ? _frames[node].state : _above[node - _framed];
  }
  [[nodiscard]] std::uint32_t parent(std::uint32_t node) const {
    return node < _base ? node - 1 : _nodes[node - _base].parent;
  }
  // Where the text of a node `push` made ends.
  [[nodiscard]] TextOffset end(std::uint32_t node) const { return _nodes[node - _base].second; }
  // How many states the stack of a node `intern` made holds.
  [[nodiscard]] std::uint32_t depth(std::uint32_t node) const {
    return node < _base ? node + 1 : _nodes[node - _base].second;
  }

  // Canonical readings often reduce to the last child visited from this parent.
  CURSIV_ALWAYS_INLINE std::uint32_t intern(std::uint32_t state, std::uint32_t parent) {
    if (parent >= _base && parent != kNoStack) [[likely]] {
      const std::uint32_t first = _nodes[parent - _base].first;
      if (first != kNoStack && _nodes[first - _base].state == state) [[likely]] return first;
    }
    const auto at = intern_node(state, parent, parent == kNoStack ? 1u : depth(parent) + 1, 0);
    if (parent >= _base && parent != kNoStack) _nodes[parent - _base].first = at;
    return at;
  }
  // A state reached while probing a held token. Its nodes carry no derivations.
  std::uint32_t probe(std::uint32_t state, std::uint32_t parent) {
    return intern_node(state, parent, 0, kNoToken);
  }
  // The node made and whether what is read on from it is read already: it
  // was made before, or it stands with another.
  struct Pushed {
    std::uint32_t node;
    bool met;
  };
  // Intern a forest node and its derivation over the last `count` children.
  Pushed push(std::uint32_t state, std::uint32_t parent, Place place, std::uint64_t heldHead,
              TextOffset heldEnd, Derivation made, std::size_t count);
  std::uint32_t choose(std::uint32_t arm, std::uint32_t path, std::uint32_t pending) {
    _choices.push_back({arm, path, pending});
    return static_cast<std::uint32_t>(_choices.size() - 1);
  }
  // Append choices from newest to oldest, stopping at the last derived node when pending.
  void append_reverse(std::vector<std::uint32_t>& out, std::uint32_t choice, bool pending) const;
  // Changes when an existing node gains a distinct derivation.
  [[nodiscard]] std::uint32_t revision() const { return _revision; }
  // Descend from the top of a reading. A reduction keeps its children, while
  // a guard inspects the same path without taking any frames off the stack.
  // Where a node stands for others the way down is the one `routes` pins,
  // else its own.
  template <bool Inspect = false>
  CURSIV_ALWAYS_INLINE std::uint32_t down(std::uint32_t node, std::uint32_t count,
                                          Routes* routes, bool keep = true) {
    if (routes == nullptr) {
      while (count != 0 && node >= _base) {
        if (Inspect && node == kNoStack) return kNoStack;
        node = _nodes[node - _base].parent;
        --count;
      }
      if (Inspect && count > node) return kNoStack;
      return node - count;
    }
    if (Inspect || _parts) [[unlikely]] return descend(node, node, count, 0, *routes, keep, Inspect);
    const std::uint32_t top = node, whole = count;
    for (; count != 0; --count) {
      if (node >= _base) [[likely]] {
        Node& n = _nodes[node - _base];
        if ((n.tag & kStands) != 0) [[unlikely]]
          return descend(top, node, count, whole - count, *routes, keep, false);
        if (keep) {
          if (node >= _fresh && node != top) [[unlikely]] noted(top, node, whole - count, true);
          n.tag |= kPassed;
          _kids.push_back(node);
        }
        node = n.parent;
      } else {
        if (keep) _kids.push_back(node);
        --node;
      }
    }
    return node;
  }
  // The readings take a token each from here: the nodes made from now on are
  // those a node may still come to stand with.
  void round() {
    forget(_front, _frontBase, _nodes.size());
    _waited.clear();
    _fresh = _base + static_cast<std::uint32_t>(_nodes.size());
    _seen.clear();
    _walkIndex.clear();
    _seenLinks.clear();
    _seenOf.clear();
  }
  // A reading waits on `node`, made in a round before: a node alike made
  // this round stands with it.
  void wait(std::uint32_t node);
  // The nodes that came to stand with one a reading had gone down already,
  // each with that one; and they are told.
  struct Late { std::uint32_t first, node; };
  [[nodiscard]] std::span<const Late> grown() const { return _late; }
  void settled() { _late.clear(); }
  // Each walk that came down through `node` since the round began: the node
  // it left from and the nodes it took down to `node`.
  template <class Visit>
  void walks(std::uint32_t node, Visit&& visit) {
    if (node < _fresh || node - _fresh >= _seenOf.size()) return;
    for (std::uint32_t at = _seenOf[node - _fresh]; at != 0; at = _seen[at - 1].next) {
      const Seen seen = _seen[at - 1];
      if (seen.links != kNoStack) {
        visit(seen.top, std::span<const std::uint32_t>(_seenLinks).subspan(seen.links, seen.depth));
        continue;
      }
      _trail.clear();
      for (std::uint32_t down = seen.top; _trail.size() != seen.depth; down = parent(down))
        _trail.push_back(down);
      visit(seen.top, std::span<const std::uint32_t>(_trail));
    }
  }
  // The first of the nodes `node` stands with.
  [[nodiscard]] std::uint32_t first_of(std::uint32_t node) const {
    const Node& n = _nodes[node - _base];
    return (n.tag & kWith) != 0 ? n.last : node;
  }
  // Where a reading that comes to stand on a node `push` made by a reduction
  // goes on from: its state, place, token in hand and indentation.
  struct Stand {
    std::uint32_t state;
    TextOffset at, invented;
    std::uint64_t held;
    TextOffset heldEnd;
    Indented indent;
  };
  [[nodiscard]] Stand stand(std::uint32_t node) const {
    const Node& n = _nodes[node - _base];
    const TextOffset invented = n.tag >> kTagBits;
    return {n.state, n.second - invented, invented, n.held, n.heldEnd, n.indent};
  }
  // Whether the reduction under way goes down where a node stands for
  // others: a walk of it met one, or its step set out down a way `pinned`.
  // It no longer does once over.
  [[nodiscard]] bool parts() const { return _parts; }
  void pinned(bool follows) { _parts = follows; }
  // `push` for the reduction under way and the ways down it takes along:
  // those that come down to the same state make nodes that stand with its
  // own, the others are read from the reduction again.
  [[gnu::cold]] CURSIV_NOINLINE Pushed push_group(std::uint32_t state, std::uint32_t parent,
                                                  Place place, std::uint64_t heldHead,
                                                  TextOffset heldEnd, Derivation made,
                                                  std::size_t count, Routes& routes);
  // Whether a reading on `node` goes down through a node that stands for
  // others.
  [[nodiscard]] bool forks(std::uint32_t node);
  // Whether some node stands for others.
  [[nodiscard]] bool branched() const { return _joined != 0; }
  // Each node `node` stands for.
  template <class Visit>
  void others(std::uint32_t node, Visit&& visit) const {
    if ((_nodes[node - _base].tag & kStands) == 0) return;
    for (std::uint32_t at = _nodes[node - _base].next; at != kNoStack; at = _nodes[at - _base].next)
      visit(at);
  }
  // What nodes `push` made alike share, whatever their parents: the state,
  // where the text ends, and the token.
  [[nodiscard]] std::tuple<std::uint32_t, TextOffset, std::uint64_t, TextOffset> key(
      std::uint32_t node) const {
    const Node& n = _nodes[node - _base];
    return {n.state, n.second, n.held, n.heldEnd};
  }
  // Where the kids the next `down` keeps begin.
  [[nodiscard]] std::uint32_t kept() const { return static_cast<std::uint32_t>(_kids.size()); }

  // The ways a node was made, the first of them, none for a frame; and one
  // of them.
  [[nodiscard]] std::uint32_t ways(std::uint32_t node) const {
    return node < _base ? kNoStack : _nodes[node - _base].first;
  }
  [[nodiscard]] const Derivation& way(std::uint32_t at) const { return _ways[at]; }
  // Unit productions crossed on a reduction, or on a forest node's shifted token.
  [[nodiscard]] std::uint32_t hops(const Tables& t, std::uint32_t node, std::uint32_t production) const {
    if (!t.derivationOf) return 0;
    const auto symbol = production == kNoProduction ? static_cast<std::uint16_t>(_nodes[node - _base].held)
                                                     : t.productionSymbol[production];
    if (symbol == kNoProduction) return 0;
    const auto under = parent(node);
    return under == kNoStack ? 0 : t.derivation(state(under), symbol);
  }
  // The `count` nodes a way was reduced over, the last read first.
  [[nodiscard]] std::span<const std::uint32_t> kids(const Derivation& made,
                                                     std::size_t count) const {
    return std::span(_kids).subspan(made.kids, count);
  }
  // `node` keeps `elected` alone of its ways.
  void settle(std::uint32_t node, std::uint32_t elected) {
    _nodes[node - _base].first = elected;
    _ways[elected].next = kNoStack;
  }

 private:
  // The low bits of `tag`, under the count of tokens of no text its reading
  // took: a reading went down it; it stands for others; it stands with the
  // node `last` names; `intern` or `probe` made it.
  static constexpr std::uint32_t kPassed = 1, kStands = 2, kWith = 4, kPlain = 8;
  static constexpr unsigned kTagBits = 4;
  // first and second are the cached child and depth of a canonical stack,
  // or the head of the derivations and text end of a forest node. The nodes
  // that stand together are listed by `next` from the first, whose `last`
  // ends the list.
  struct Node {
    std::uint32_t state;
    std::uint32_t second;
    std::uint64_t held;
    TextOffset heldEnd;
    std::uint32_t parent;
    std::uint32_t tag = 0;
    std::uint32_t first = kNoStack;
    std::uint32_t next = kNoStack;
    std::uint32_t last = kNoStack;
    Indented indent{};
  };
  static_assert(sizeof(Node) == 48);

  // Where a table keeps the node of a canonical stack, the first of nodes
  // alike whatever their parents, and the one of those over `parent`.
  [[nodiscard]] static std::uint32_t place_of(const Node& n);
  [[nodiscard]] static std::uint32_t place_with(std::uint32_t first, std::uint32_t parent);
  [[gnu::cold]] CURSIV_NOINLINE void grow(bool front, std::size_t size);
  // Advance the origin past all entries from the previous search or round.
  static void forget(std::vector<std::uint32_t>& slots, std::uint32_t& base, std::size_t count) {
    if (count < kSlotWrap - base) [[likely]] base += static_cast<std::uint32_t>(count);
    else {
      std::ranges::fill(slots, 0u);
      base = 1;
    }
  }
  std::uint32_t intern_node(std::uint32_t state, std::uint32_t parent, std::uint32_t depth,
                            std::uint64_t held);
  Pushed add_way(std::uint32_t node, Derivation made, std::size_t count);
  // The rest of a walk down from `top`, `done` nodes down: `count` nodes
  // from `node`, where nodes stand for others, a guard inspects, or the walk
  // follows a way pinned. It takes the way `routes` pins, else each node's
  // own, and has the other ways read from the reduction again; a reduction
  // takes them along where they are plain.
  CURSIV_NOINLINE std::uint32_t descend(std::uint32_t top, std::uint32_t node, std::uint32_t count,
                                        std::uint32_t done, Routes& routes, bool keep, bool inspect);
  // A walk from `top` comes down through `node`, made this round, `depth`
  // nodes down, by each node's `own` way or by the last kids kept: it is
  // read again should `node` gain another to stand with.
  CURSIV_NOINLINE void noted(std::uint32_t top, std::uint32_t node, std::uint32_t depth, bool own);

  std::vector<Node> _nodes;
  // Per place, the node kept there counted from a base: in `_slots` the
  // `_kept` nodes of canonical stacks, in `_front` the nodes `push` made
  // this round and those readings wait on. A slot that names no node is free.
  std::vector<std::uint32_t> _slots = std::vector<std::uint32_t>(64, 0u);
  std::vector<std::uint32_t> _front = std::vector<std::uint32_t>(64, 0u);
  static constexpr std::uint32_t kSlotWrap = 0xC0000000u;
  std::uint32_t _slotBase = 1, _frontBase = 1;
  std::uint32_t _kept = 0;
  std::vector<std::uint32_t> _waited;
  // Completed pages stay in place as the forest grows. The first page grows
  // with small searches and later searches reuse the pages already built.
  class Ways {
   public:
    Ways() { _pages.emplace_back(1); }
    const Derivation& operator[](std::size_t i) const { return _pages[i / kPage][i % kPage]; }
    Derivation& operator[](std::size_t i) { return _pages[i / kPage][i % kPage]; }
    std::size_t size() const { return _size; }
    void truncate(std::size_t size) { _size = size; }
    void push_back(Derivation way) {
      const auto page = _size / kPage, at = _size % kPage;
      if (page == _pages.size()) _pages.emplace_back().reserve(kPage);
      auto& ways = _pages[page];
      if (at == ways.size()) ways.push_back(way);
      else ways[at] = way;
      ++_size;
    }

   private:
    static constexpr std::size_t kPage = 256;
    std::vector<std::vector<Derivation>> _pages;
    std::size_t _size = 1;
  } _ways;
  std::vector<std::uint32_t> _kids;
  // The stack stood on.
  const Frame* _frames = nullptr;
  std::uint32_t _framed = 0;
  std::vector<std::uint32_t> _above;
  std::uint32_t _base = 0;
  std::uint32_t _revision = 0;
  struct Choice { std::uint32_t arm, path, pending; };
  std::vector<Choice> _choices;
  // The second way identifies a node's current list. After an election
  // the next pair gets a fresh id. Only later ways need hash slots.
  struct Alternative {
    std::uint64_t hash = 0;
    std::uint32_t pair = 0, way = 0;
  };
  std::vector<std::uint32_t> _pairs;
  std::vector<std::size_t> _indexed;
  std::vector<Alternative> _alternatives;
  void grow_alternatives();
  // How many nodes came to stand with another, doubled; and per node what
  // `forks` found at that count, in bit zero.
  std::uint32_t _joined = 0;
  std::vector<std::uint32_t> _forks;
  std::vector<Late> _late;
  // The first node of the round under way; the walks that came down through
  // its nodes, each with the nodes it took from `links` on, or kNoStack for
  // each node's own, and per node of the round the last of them plus one.
  std::uint32_t _fresh = 0;
  struct Seen { std::uint32_t top, links, depth, next; };
  std::vector<Seen> _seen;
  std::unordered_multimap<std::uint64_t, std::uint32_t> _walkIndex;
  std::vector<std::uint32_t> _seenLinks, _seenOf, _trail;
  // Each member follows its own stack below the first fork, for _groupRest more nodes.
  struct Member { std::uint32_t node, under; };
  std::vector<Member> _group;
  std::vector<std::uint32_t> _groupKids;
  std::uint32_t _groupRest = 0;
  bool _parts = false;
};

// A reading's stack, resume point, text position, token and indentation.
struct Reading {
  std::uint32_t node = kNoStack;
  std::uint32_t resume = 0;
  const char* at = nullptr;
  Token tok{nullptr, 0};
  Indented indented{};
  // This part of a derived run, copied or assigned as a whole.
  Reading& reading() noexcept { return *this; }
  const Reading& reading() const noexcept { return *this; }
  auto site(std::uint32_t first) const {
    return std::tuple(node, first, at, tok.end, tok.head, indented.level, indented.bracket);
  }
};
using SplitSite = decltype(Reading{}.site(0));

struct Explorer : Reading {
  struct Closure;
  // With `routes` its nodes keep how they were made and stand together where
  // alike; with `closure` alone an empty reduction it took before ends it.
  struct Options {
    Routes* routes = nullptr;
    Closure* closure = nullptr;
    bool keepShift = true;
  };
  Machine& text;
  Cactus& stacks;
  Options options;

  Explorer(Machine& text, Cactus& stacks, const Reading& reading,
           Options options = {nullptr, nullptr, true})
      : Reading(reading), text(text), stacks(stacks), options(options) {}

  Exit step() {
    ++text.explored;
    return text.t.explore(*this);
  }

  // A run comes back after each token it shifts, and says what it derives.
  static constexpr bool kSteps = true;
  CURSIV_ALWAYS_INLINE Machine& lexing() { return text; }
  CURSIV_NOINLINE void push(std::uint32_t state, std::uint32_t production,
                             Token held = {nullptr, 0});
  // Carry the reduction's production to its shared goto for ranking.
  CURSIV_ALWAYS_INLINE NodeCount pop(std::uint32_t count, std::uint32_t production) {
    solid = count > fresh;
    fresh -= solid ? fresh : count;
    left = count;
    kids = stacks.kept();
    node = stacks.down(node, count, options.routes, options.keepShift);
    return production;
  }
  CURSIV_ALWAYS_INLINE std::uint32_t under(std::uint32_t depth = 0) const {
    if (!depth) return stacks.state(node);
    const auto below = stacks.down<true>(node, depth, options.routes, options.keepShift);
    return below == kNoStack ? kNoStack : stacks.state(below);
  }
  CURSIV_ALWAYS_INLINE NodeCount here(std::uint32_t production) {
    left = 0;
    solid = false;
    return production;
  }
  CURSIV_ALWAYS_INLINE void settle() {}
  // Its steps write no records, and its frames grow as they are pushed.
  static constexpr bool roomy(bool, bool) { return true; }
  static constexpr bool flushed() { return true; }
  static void make_room() {}
  CURSIV_ALWAYS_INLINE void forget(const char*) {}
  // The token taken: its node is made by `shifted`, once the step has moved
  // the indentation.
  CURSIV_ALWAYS_INLINE void shift(std::uint32_t state, std::uint32_t, Token token) {
    if (token.end == text.src + token.begin(text)) ++invented;
    from = under();
    at = token.end;
    left = 0;
    resume = 2 * state;
    taken = token;
  }
  template <unsigned Shapes, class Fuse = std::nullptr_t>
  CURSIV_ALWAYS_INLINE NodeCount close(NodeCount open, std::uint32_t, const char*,
                                       Fuse&& = nullptr) {
    return open;
  }
  template <class Fuse>
  CURSIV_ALWAYS_INLINE void take(std::uint32_t, std::uint32_t, Fuse&&) {}
  CURSIV_ALWAYS_INLINE void accept() {}
  // Makes the node of the token taken; `Exit::joined` where what is read on
  // from it is read already.
  CURSIV_NOINLINE Exit shifted();

  // Where its nodes stand: the text read, past the tokens with no text.
  [[nodiscard]] TextOffset read() const {
    return static_cast<TextOffset>(at - text.src) + invented;
  }
  // The node of `state` with `held` in hand or shifted, made by `production`.
  std::uint32_t made(std::uint32_t state, Token held, std::uint32_t production);

  // Whether it took the empty reduction of `production` before from the
  // same node, place and token.
  bool visited(std::uint32_t production, const char* p, Token held) const;
  // What the reduction at hand met, 0 for nothing: `kMet`, the node it made
  // is read on from already; `kParted`, a way down that other nodes stand
  // with.
  static constexpr std::uint8_t kMet = 1, kParted = 2;
  std::uint8_t events = 0;
  // Has the other ways down read from the reduction again, which step `again`
  // takes with these operands; true where this reading ends there.
  [[gnu::cold]] CURSIV_NOINLINE bool parted(State<Explorer>* again, const char* p, NodeCount at,
                                            const char* tokenEnd, std::uint64_t tokenHead);

  // The token it shifted last and the number of zero-width tokens shifted.
  Token taken{nullptr, 0};
  TextOffset invented = 0;

  // The actions of the split and the number of trailing fallbacks.
  std::uint32_t arms = 0;
  std::uint32_t armCount = 0;
  std::uint32_t rereads = 0;
  // The state it shifted its last token from.
  std::uint32_t from = 0;
  // How many frames on top it made of no text, and whether the reduction
  // under way pops one that holds some.
  std::uint32_t fresh = 0;
  bool solid = false;
  // Its ways down, where it keeps how it made its nodes; the nodes its
  // reduction popped, where they begin among the kids, and the split action
  // still to derive.
  std::uint32_t left = 0;
  std::uint32_t kids = 0;
  std::uint32_t arm = kNoStack;
};

}  // namespace cursiv::engine
