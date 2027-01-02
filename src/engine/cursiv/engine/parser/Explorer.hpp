// A reading of the text that writes no tree: the language's steps run over
// it as they run over the machine, one token at a time, its stack a path of
// a cactus that every reading of one search shares.
#pragma once

#include <algorithm>
#include <cstdint>
#include <span>
#include <tuple>
#include <utility>
#include <vector>

#include "cursiv/engine/parser/Machine.hpp"
#include "cursiv/engine/parser/Memo.hpp"
#include "cursiv/engine/parser/StampedMap.hpp"
#include "cursiv/engine/parser/Tables.hpp"
#include "cursiv/utils/macros.hpp"

namespace cursiv::engine {

// A shifted token, or a production reduced over the `count` nodes from `kids`
// on, last read first, then alone by each of the `units` productions kept
// after them; with the choices taken since its last derived node.
struct Derivation {
  std::uint32_t production = kNoProduction;
  std::uint32_t kids = 0;
  std::uint16_t count = 0;
  std::uint16_t units = 0;
  std::uint32_t arm = kNoStack;
};

struct Routes;

// Shared stacks, identified by one node. Between clears an instance either
// shares the stacks of the same states (`intern`), or keeps a node per state,
// parent, place and token in hand, with the ways readings made it (`push`).
class Cactus {
 public:
  static constexpr TextOffset kNoHeldEnd = kNoStack;
  static_assert(kMaxDocument < kNoHeldEnd);

  // What keeps the exploration under way, none where it is not kept.
  Memo* memo = nullptr;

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
  void clear(std::span<const Frame> stack = {},
             std::span<const std::uint32_t> above = {}) {
    _plain.forget(_nodes.size());
    round();
    _nodes.clear();
    _ways.clear();
    _choices.clear();
    _kids.clear();
    _alternatives.clear();
    _joined = false;
    _late = kNoStack;
    _group.clear();
    pinned(false);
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
  [[nodiscard]] std::span<const Frame> frames(std::uint32_t node) const {
    return {_frames, node + 1};
  }
  // How many nodes were made.
  [[nodiscard]] std::size_t size() const { return _nodes.size(); }
  [[nodiscard]] std::uint32_t state(std::uint32_t node) const {
    if (node >= _base) return _nodes[node - _base].state;
    const std::uint32_t state =
        node < _framed ? _frames[node].state : _above[node - _framed];
    if (memo != nullptr) memo->frame(_base - 1 - node, state);
    return state;
  }
  [[nodiscard]] std::uint32_t parent(std::uint32_t node) const {
    return node < _base ? node - 1 : _nodes[node - _base].parent;
  }
  // Where the text of a node `push` made ends.
  [[nodiscard]] TextOffset end(std::uint32_t node) const {
    return _nodes[node - _base].end;
  }

  // Canonical readings often reduce to the last child visited from this parent.
  CURSIV_ALWAYS_INLINE std::uint32_t intern(std::uint32_t state,
                                            std::uint32_t parent) {
    if (parent >= _base && parent != kNoStack) [[likely]] {
      const std::uint32_t first = _nodes[parent - _base].first;
      if (first != kNoStack && _nodes[first - _base].state == state) [[likely]]
        return first;
    }
    const auto at = intern_node(state, parent);
    if (parent >= _base && parent != kNoStack)
      _nodes[parent - _base].first = at;
    return at;
  }
  // The same over a node `push` made, whose first child is not kept.
  std::uint32_t probe(std::uint32_t state, std::uint32_t parent) {
    return intern_node(state, parent);
  }
  // The node made and whether what is read on from it is read already: it
  // was made before, or it stands with another.
  struct Pushed {
    std::uint32_t node;
    bool met;
  };
  // Intern a derivation over the last children kept, reusing the group of
  // the same reduction.
  Pushed push(std::uint32_t state, std::uint32_t parent, Place place,
              std::uint64_t heldHead, TextOffset heldEnd, Derivation made,
              std::uint32_t group = kNoStack);
  // Takes split action `arm` after the choices `pending` since the last derived
  // node.
  std::uint32_t choose(std::uint32_t arm, std::uint32_t pending) {
    _choices.push_back({arm, pending});
    return static_cast<std::uint32_t>(_choices.size() - 1);
  }
  // Appends those choices, from newest to oldest.
  void append_reverse(std::vector<std::uint32_t>& out,
                      std::uint32_t choice) const;
  // Changes when an existing node gains a distinct derivation.
  [[nodiscard]] std::uint32_t revision() const {
    return static_cast<std::uint32_t>(_ways.size());
  }
  // Descends from the top of a reading, whose children a reduction keeps. Where
  // a node stands for others the way down is the one `routes` pins, else its
  // own.
  CURSIV_ALWAYS_INLINE std::uint32_t down(std::uint32_t node,
                                          std::uint32_t count, Routes* routes,
                                          bool keep = true) {
    if (routes && _parts) [[unlikely]] {
      if (count != 1 || _member == kNoStack || _kids.size() == _kids.capacity())
        return descend(node, node, count, 0, *routes, keep);
      _kids.push_back(_member);
      _parts = false;
      return parent(take_member());
    }
    const std::uint32_t top = node, whole = count;
    if (!routes || !keep) {
      for (; count != 0 && node >= _base; --count) {
        const Node& n = _nodes[node - _base];
        if (routes && (n.tag & kStands) != 0) [[unlikely]]
          return descend(top, node, count, whole - count, *routes, false);
        node = n.parent;
      }
      return node - count;
    }
    for (; count && _kids.size() != _kids.capacity(); --count) {
      const auto child = node;
      if (node >= _base) [[likely]] {
        Node& n = _nodes[node - _base];
        if ((n.tag & kStands) != 0) [[unlikely]]
          break;
        n.tag |= kPassed;
        node = n.parent;
      } else
        --node;
      _kids.push_back(child);
      if (child >= _fresh && child != top) [[unlikely]]
        noted(top, child, 0);
    }
    if (count) return descend(top, node, count, whole - count, *routes, true);
    return node;
  }
  // A node like `node` whose stack goes down through `member` alone.
  CURSIV_NOINLINE std::uint32_t alone(std::uint32_t node, std::uint32_t member);
  // A reading on `top` goes on as the stack under it tells: a parent that
  // stack gains reads it again.
  void asked(std::uint32_t top);
  // Whether no stack joins those of `node` any more.
  [[nodiscard]] bool whole(std::uint32_t node) const {
    return node < _fresh || (_nodes[node - _base].tag & kClosed) != 0;
  }
  // Has those that would still join them stand apart.
  CURSIV_NOINLINE void close(std::uint32_t node);
  // The readings take a token each from here: the nodes made from now on are
  // those a node may still come to stand with.
  void round() {
    _front.forget(_nodes.size());
    _fresh = _base + static_cast<std::uint32_t>(_nodes.size());
    _seen.clear();
    _walkIndex.clear();
    _seenLinks.clear();
    _seenOf.clear();
  }
  // A reading waits on `node`, made in a round before: a node alike made
  // this round stands with it.
  void wait(std::uint32_t node);
  // One reduction adds parents to one group. Take the first member added after
  // a walk.
  std::uint32_t take_late() { return std::exchange(_late, kNoStack); }
  [[nodiscard]] std::uint32_t next(std::uint32_t node) const {
    return _nodes[node - _base].next;
  }
  // Head of the walks through this node in the current round, or zero.
  [[nodiscard]] std::uint32_t walks_from(std::uint32_t node) const {
    return node - _fresh < _seenOf.size() ? _seenOf[node - _fresh] : 0;
  }
  // Walks down to this node. An empty path follows the original parents.
  template <class Visit>
  void walks(std::uint32_t node, Visit&& visit) const {
    for (std::uint32_t at = walks_from(node); at != 0;
         at = _seen[at - 1].next) {
      const Seen& seen = _seen[at - 1];
      visit(seen.top, std::span(_seenLinks).subspan(seen.links, seen.count));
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
    [[nodiscard]] std::uint32_t resume() const {
      return 2 * state + (heldEnd != kNoHeldEnd);
    }
    [[nodiscard]] Token token(const char* src) const {
      return heldEnd == kNoHeldEnd ? Token{} : Token{src + heldEnd, held};
    }
  };
  [[nodiscard]] Stand stand(std::uint32_t node) const {
    const Node& n = _nodes[node - _base];
    const TextOffset invented = n.tag >> kTagBits;
    return {n.state, n.end - invented, invented, n.held, n.heldEnd, n.indent};
  }
  // A reduction may cross a fork or start on a pinned path. A single pop
  // takes the new member directly. A longer walk pins it first.
  [[nodiscard]] bool parts() const { return _parts; }
  void pinned(bool follows, std::uint32_t member = kNoStack) {
    _parts = follows;
    _member = member;
  }
  std::uint32_t take_member() { return std::exchange(_member, kNoStack); }
  // Only a reduction taking other paths along needs `push_group`.
  [[nodiscard]] bool grouped() const { return !_group.empty(); }
  // Push the group together, replaying paths that reach a different state.
  CURSIV_NOINLINE Pushed push_group(std::uint32_t state, std::uint32_t parent,
                                    Place place, std::uint64_t heldHead,
                                    TextOffset heldEnd, Derivation made,
                                    const Explorer& x);
  // Whether a reading on `node` goes down through a node that stands for
  // others.
  [[nodiscard]] CURSIV_ALWAYS_INLINE bool forks(std::uint32_t node) {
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
  // Whether some node stands for others.
  [[nodiscard]] bool branched() const { return _joined; }
  // Each node `node` stands for.
  template <class Visit>
  void others(std::uint32_t node, Visit&& visit) const {
    if ((_nodes[node - _base].tag & kStands) == 0) return;
    for (std::uint32_t at = _nodes[node - _base].next; at != kNoStack;
         at = next(at))
      visit(at);
  }
  // Where the kids the next `down` keeps begin.
  [[nodiscard]] std::uint32_t kept() const {
    return static_cast<std::uint32_t>(_kids.size());
  }

  // The first way in the list, or none for a frame. Way zero lives in
  // its node, later derivations are numbered from one in the shared array.
  [[nodiscard]] std::uint32_t ways(std::uint32_t node) const {
    return node < _base ? kNoStack : _nodes[node - _base].first;
  }
  [[nodiscard]] const Derivation& way(std::uint32_t node,
                                      std::uint32_t at) const {
    return at == 0 ? _nodes[node - _base].made : _ways[at - 1].made;
  }
  [[nodiscard]] std::uint32_t next_way(std::uint32_t at) const {
    return at == 0 ? kNoStack : _ways[at - 1].next;
  }
  // Lists a production reduced over the node about to be made.
  CURSIV_ALWAYS_INLINE void climb(std::uint32_t production) {
    _kids.push_back(production);
  }
  // The production of a way under the last of its first `unit` units.
  [[nodiscard]] std::uint32_t reduced(const Derivation& way,
                                      std::uint32_t unit) const {
    return unit == 0 ? way.production : _kids[way.kids + way.count + unit - 1];
  }
  // The unit productions the goto of `production` crossed from the state under
  // `node`.
  [[nodiscard]] std::uint32_t hops(const Tables& t, Tables::HopCache& cache,
                                   std::uint32_t node,
                                   std::uint32_t production) const {
    const Node& n = _nodes[node - _base];
    return t.derivation(cache, state(n.parent), production,
                        static_cast<std::uint16_t>(n.held));
  }
  // The nodes a way was reduced over, the last read first.
  [[nodiscard]] std::span<const std::uint32_t> kids(
      const Derivation& made) const {
    return std::span(_kids).subspan(made.kids, made.count);
  }
  // `node` keeps `elected` alone of its ways.
  void settle(std::uint32_t node, std::uint32_t elected) {
    _nodes[node - _base].first = elected;
    if (elected != 0) _ways[elected - 1].next = kNoStack;
  }

 private:
  // The low bits of `tag`, under the count of tokens of no text its reading
  // took: a reading went down it; it stands for others; it stands with the
  // node `last` names; `intern` or `probe` made it; no node joins it.
  static constexpr std::uint32_t kPassed = 1, kStands = 2, kWith = 4,
                                 kPlain = 8, kClosed = 16;
  static constexpr unsigned kTagBits = 5;
  // first holds a cached child or a derivation. A group links its members by
  // next and keeps the tail in last. A lone node names itself as tail once a
  // fork is known below it.
  struct Node {
    std::uint32_t state;
    TextOffset end;
    std::uint64_t held;
    TextOffset heldEnd;
    std::uint32_t parent;
    std::uint32_t tag = 0;
    std::uint32_t first = kNoStack;
    std::uint32_t next = kNoStack;
    std::uint32_t last = kNoStack;
    Indented indent{};
    Derivation made{};
  };
  static_assert(sizeof(Node) == 64);

  [[nodiscard]] static std::uint32_t place_of(const Node& n);
  // The slot matching a stack node, or the vacant slot for it.
  std::uint32_t& slot_for(const Node& n, auto matches);
  // Slots store node indices relative to a base. Advancing it clears the table.
  struct Index {
    std::vector<std::uint32_t> slots = std::vector<std::uint32_t>(64, 0u);
    std::uint32_t base = 1;
    std::uint32_t room = static_cast<std::uint32_t>(slots.size() / 2);

    void forget(std::size_t count) {
      room = static_cast<std::uint32_t>(slots.size() / 2);
      constexpr std::uint32_t kSlotWrap = 0xC0000000u;
      if (count < kSlotWrap - base) [[likely]]
        base += static_cast<std::uint32_t>(count);
      else {
        std::ranges::fill(slots, 0u);
        base = 1;
      }
    }
  };
  CURSIV_COLD CURSIV_NOINLINE void grow(Index& index, std::size_t extra = 1);
  CURSIV_NOINLINE std::uint32_t intern_node(std::uint32_t state,
                                            std::uint32_t parent);
  CURSIV_NOINLINE Pushed add_way(std::uint32_t node, Derivation made);
  // The rest of a walk down from `top`, `done` nodes down: `count` nodes
  // from `node`. It takes the way `routes` pins, else each node's own, and
  // has the other ways read again; a reduction takes the plain ones along.
  CURSIV_NOINLINE std::uint32_t descend(std::uint32_t top, std::uint32_t node,
                                        std::uint32_t count, std::uint32_t done,
                                        Routes& routes, bool keep);
  // Replay this walk if the node gains a parent. Only a departure from the
  // original parents needs the last `count` children to identify the path.
  CURSIV_NOINLINE void noted(std::uint32_t top, std::uint32_t node,
                             std::uint32_t count);

  std::vector<Node> _nodes;
  struct Alternative {
    Derivation made;
    std::uint32_t next, group, collision;
  };
  std::vector<Alternative> _ways;
  std::vector<std::uint32_t> _kids;
  // First node of the search and first node of this round.
  std::uint32_t _base = 0, _fresh = 0;
  bool _joined = false, _parts = false;
  std::uint32_t _member = kNoStack;
  Index _front;  // Nodes made this round or kept by waiting readings.
  // The stack stood on.
  const Frame* _frames = nullptr;
  std::uint32_t _framed = 0;
  std::vector<std::uint32_t> _above;
  Index _plain;  // Canonical stacks and probes.
  struct Choice {
    std::uint32_t arm, pending;
  };
  std::vector<Choice> _choices;
  // The second way starts a group. Later ways with the same path hash
  // link through collision, newest first.
  StampedMap<std::uint64_t, std::uint32_t> _alternatives;
  std::uint32_t _late = kNoStack;
  // Walks down this round's nodes, linked from the last walk plus one.
  // A walk follows its saved links or the nodes' own parents.
  struct Seen {
    std::uint32_t top, links, count, next, collision;
  };
  std::vector<Seen> _seen;
  StampedMap<std::uint64_t, std::uint32_t> _walkIndex;
  std::vector<std::uint32_t> _seenLinks, _seenOf;
  // Each member follows its own stack below the fork the reduction shares,
  // for _groupRest more nodes.
  struct Member {
    std::uint32_t node, under;
  };
  std::vector<Member> _group;
  std::uint32_t _groupRest = 0;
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
    return std::tuple(node, first, at, tok.end, tok.head, indented.level,
                      indented.bracket);
  }
};
using SplitSite = decltype(Reading{}.site(0));

struct Explorer : Reading {
  struct Closure;
  // With `routes` its nodes keep how they were made and stand together where
  // alike; with `closure` a step taken before from the same place ends it.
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
  CURSIV_ALWAYS_INLINE void pop(std::uint32_t count) {
    left = count;
    node = stacks.down(node, count, options.routes, options.keepShift);
  }
  CURSIV_ALWAYS_INLINE std::uint32_t under() const {
    return stacks.state(node);
  }
  CURSIV_ALWAYS_INLINE void here() { left = 0; }
  // Whether its nodes keep what made them, for an election to rank them.
  CURSIV_ALWAYS_INLINE bool ranked() const {
    return options.routes && options.keepShift && text.t.productions != nullptr;
  }
  // The production of the reduction under way, carried to its goto for ranking.
  CURSIV_ALWAYS_INLINE NodeCount reduced(std::uint32_t reduction) const {
    return ranked() ? text.t.productions[reduction] : kNoProduction;
  }
  // Takes `reduction` over the symbol just reduced, which gets no node.
  CURSIV_ALWAYS_INLINE void climb(std::uint32_t reduction) {
    if (!ranked()) return;
    stacks.climb(text.t.productions[reduction]);
    ++climbed;
  }
  CURSIV_ALWAYS_INLINE void settle(TextOffset) const {}
  // Its steps write no records, and its frames grow as they are pushed.
  static constexpr bool roomy(bool, bool) { return true; }
  static constexpr bool ready(bool) { return true; }
  static void make_room() {}
  CURSIV_ALWAYS_INLINE void forget(const char*) const {}
  // The token taken: its node is made by `shifted`, once the step has moved
  // the indentation.
  CURSIV_ALWAYS_INLINE void shift(std::uint32_t state, std::uint32_t,
                                  Token token) {
    if (token.end == text.src + token.begin()) ++invented;
    at = token.end;
    left = 0;
    resume = 2 * state;
    taken = token;
  }
  CURSIV_ALWAYS_INLINE void accept() const {}
  // Makes the node of the token taken; `Exit::joined` where what is read on
  // from it is read already.
  CURSIV_NOINLINE Exit shifted();

  // Where its nodes stand: the text read, past the tokens with no text.
  [[nodiscard]] TextOffset read() const {
    return static_cast<TextOffset>(at - text.src) + invented;
  }
  // The node of `state` with `held` in hand or shifted, made by `production`.
  std::uint32_t made(std::uint32_t state, Token held, std::uint32_t production);

  // Whether a reading took the empty reduction that cell or state `reduction`
  // gives, or with none went on from a goto, before from the same node, place
  // and token.
  bool visited(std::uint32_t reduction, const char* p, Token held) const;
  // What the reduction at hand met, 0 for nothing: `kMet`, the node it made
  // is read on from already; `kParted`, a way down that other nodes stand
  // with.
  static constexpr std::uint8_t kMet = 1, kParted = 2;
  std::uint8_t events = 0;
  // Has the other ways down read from the reduction again, which step `again`
  // takes with these operands; true where this reading ends there.
  CURSIV_NOINLINE bool parted(State<Explorer>* again, const char* p,
                              NodeCount at, const char* tokenEnd,
                              std::uint64_t tokenHead);

  // The node whose state read a token last.
  std::uint32_t reader = kNoStack;
  // The token it shifted last and the number of zero-width tokens shifted.
  Token taken{nullptr, 0};
  TextOffset invented = 0;

  // The actions of the split it stopped at; none elsewhere.
  Arms arms;
  // The number of empty frames on top while probing a completion.
  std::uint32_t fresh = 0;
  // How many nodes the reduction popped, how many units it climbed since, and
  // the split action still to derive.
  std::uint32_t left = 0;
  std::uint32_t climbed = 0;
  std::uint32_t arm = kNoStack;
};

}  // namespace cursiv::engine
