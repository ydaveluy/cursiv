#include <array>
#include <cstdint>
#include <map>
#include <random>
#include <tuple>
#include <vector>

#include "cursiv/Check.hpp"
#include "cursiv/engine/parser/Explorer.hpp"
#include "cursiv/engine/parser/Routes.hpp"
#include "cursiv/engine/parser/Split.hpp"

namespace {

using namespace cursiv;
using namespace cursiv::engine;

void the_first_shift_has_a_derivation_before_clear() {
  Cactus stacks;
  const auto leaf = stacks.push(1, kNoStack, {1}, 1, 1, {}, 0);
  const auto& way = stacks.way(leaf.node, stacks.ways(leaf.node));
  CHECK(leaf.node == stacks.base() && stacks.size() == 1);
  CHECK(way.production == kNoProduction && way.arm == kNoStack &&
        way.next == kNoStack);
}

void a_node_stands_for_its_state_parent_place_and_token() {
  const std::array<Frame, 17> frames{};
  Cactus graph;
  graph.clear(frames);
  using Key = std::tuple<std::uint32_t, std::uint32_t, TextOffset,
                         std::uint64_t, TextOffset>;
  std::map<Key, std::uint32_t> known;
  std::mt19937 random(20261118);
  for (unsigned i = 0; i < 40000; ++i) {
    const TextOffset end = 8 * (random() % 32);
    const std::uint32_t state = random() % 256;
    const std::uint32_t parent = random() % frames.size();
    const unsigned held = random() % 4;
    const std::uint64_t head =
        held == 0 ? 0 : std::uint64_t{end + held} << 32 | held;
    const TextOffset until = held == 0 ? Cactus::kNoHeldEnd : end + 16;
    const std::uint32_t node =
        graph.push(state, parent, {end}, head, until, {}, 0).node;
    const auto [at, made] =
        known.try_emplace(Key{state, parent, end, head, until}, node);
    CHECK(at->second == node && graph.size() == known.size());
    CHECK(graph.state(node) == state && graph.parent(node) == parent &&
          graph.end(node) == end);
  }
  for (const auto& [key, expected] : known) {
    const auto& [state, parent, end, head, until] = key;
    CHECK(graph.push(state, parent, {end}, head, until, {}, 0).node ==
          expected);
  }
  CHECK(graph.size() == known.size());
}

void a_state_over_many_parents_makes_a_node_each() {
  const std::array<Frame, 1> frames{{{0, 0}}};
  Cactus graph;
  graph.clear(frames);
  std::vector<std::uint32_t> parents, nodes;
  for (std::uint32_t i = 0; i < 4096; ++i)
    parents.push_back(
        graph.push(1000 + i, 0, {8}, 0, Cactus::kNoHeldEnd, {}, 0).node);
  for (const std::uint32_t parent : parents) {
    nodes.push_back(
        graph.push(7, parent, {16}, 0, Cactus::kNoHeldEnd, {}, 0).node);
    CHECK(graph.parent(nodes.back()) == parent);
  }
  CHECK(graph.size() == 2 * parents.size());
  for (std::size_t i = 0; i < parents.size(); ++i)
    CHECK(graph.push(7, parents[i], {16}, 0, Cactus::kNoHeldEnd, {}, 0).node ==
          nodes[i]);
  CHECK(graph.size() == 2 * parents.size());
}

void a_group_only_replays_members_with_a_different_goto_state() {
  std::array<Frame, 32> frames{};
  frames.back().state = 1;
  Cactus graph;
  graph.clear(frames);
  for (std::uint32_t i = 0; i < frames.size(); ++i)
    graph.push(2, i, {1}, 0, Cactus::kNoHeldEnd, {}, 0);
  Routes routes;
  const auto first = graph.base();
  const auto middle =
      graph.push(5, first, {1}, 0, Cactus::kNoHeldEnd, {}, 0).node;
  const auto top =
      graph.push(6, middle, {1}, 0, Cactus::kNoHeldEnd, {}, 0).node;
  const Tables tables{};
  CstRun tape;
  Machine text(tables, "a", tape, kNoCancel);
  Routes probe;
  CHECK(graph.down(top, 1, &probe, false) == middle);
  CHECK(graph.down<true>(top, 2, &probe, false) == first);
  CHECK(probe.forks.empty() && !graph.parts() && graph.kept() == 0);
  CHECK(graph.down(top, 3, &probe, false) == 0);
  CHECK(probe.top == top && probe.forks.size() == frames.size() - 1);
  if (!probe.forks.empty()) {
    probe.follow(probe.forks.back());
    CHECK(graph.down(top, 3, &probe, false) == frames.size() - 1);
    CHECK(graph.down<true>(top, 3, &probe, false) == frames.size() - 1);
    CHECK(graph.down<true>(top, 3 + frames.size(), &probe, false) == kNoStack);
  }
  CHECK(graph.kept() == 0);
  graph.pinned(false);

  // The lower fork shares a reduction only on the original path through the
  // upper one.
  const auto other =
      graph.push(7, first, {1}, 0, Cactus::kNoHeldEnd, {}, 0).node;
  const auto upper =
      graph.push(6, other, {1}, 0, Cactus::kNoHeldEnd, {}, 0).node;
  CHECK(graph.down(top, 3, &routes) == 0);
  CHECK(routes.forks.size() == frames.size());
  graph.pinned(false);
  routes = {};
  routes.share = true;
  Explorer x(text, graph, {.node = top, .at = text.end}, {.routes = &routes});
  x.push(3, x.pop(3, 0));
  CHECK(graph.size() == 2 * frames.size() + 3);
  graph.others(x.node, [&](auto sibling) {
    const auto kids = graph.kids(graph.way(sibling, graph.ways(sibling)), 3);
    CHECK(kids[0] == top && kids[1] == middle &&
          kids[2] == first + graph.parent(sibling));
  });
  CHECK(routes.forks.size() == 2 && routes.pins.size() == 2 &&
        routes.head == kNoStack);
  if (routes.forks.size() == 2) {
    CHECK(routes.pins[routes.forks.front()].node == upper);
    const auto pin = routes.pins[routes.forks.back()];
    CHECK(pin.first == first && pin.node == first + frames.size() - 1 &&
          pin.parent == kNoStack);
    routes.follow(routes.forks.back());
    graph.pinned(true);
    x.node = top;
    x.arm = graph.choose(1, kNoStack, kNoStack);
    x.push(4, x.pop(3, 0));
    CHECK(graph.parent(x.node) == frames.size() - 1);
    const auto kids = graph.kids(graph.way(x.node, graph.ways(x.node)), 3);
    CHECK(kids[0] == top && kids[1] == middle && kids[2] == pin.node);
    CHECK(x.events == Explorer::kParted && routes.arm != kNoStack);

    routes.follow(routes.forks.front());
    routes.forks.clear();
    graph.pinned(true);
    x.node = top;
    x.push(9, x.pop(3, 0));
    CHECK(routes.forks.size() == frames.size() - 1);
    const auto path = graph.kids(graph.way(x.node, graph.ways(x.node)), 3);
    CHECK(path[0] == upper && path[1] == other && path[2] == first);
  }
}

void a_group_replays_only_the_parents_it_added_in_order() {
  const std::array<Frame, 4> frames{};
  Cactus graph;
  graph.clear(frames);
  Routes routes;
  routes.propagation = Routes::Propagation::allowed;
  const auto head = graph.push(2, 0, {1}, 0, Cactus::kNoHeldEnd, {}, 0).node;
  CHECK(graph.down(head, 1, &routes) == 0);
  const auto top = head + 1;
  for (auto parent : {1u, 2u, 0u, 3u})
    graph.push(1, parent, {1}, 0, Cactus::kNoHeldEnd, {}, 0);
  const Tables tables{};
  CstRun tape;
  Machine text(tables, "a", tape, kNoCancel);
  Explorer x(text, graph, {.node = top, .at = text.end}, {.routes = &routes});
  x.push(2, x.pop(1, 0));
  CHECK(x.parted(nullptr, text.end, 0, nullptr, 0));
  std::vector<std::uint32_t> parents;
  for (const auto& entry : routes.entries) {
    CHECK(entry.reading.node == head);
    const auto& pin = routes.pins.at(entry.again.pin);
    CHECK(pin.first == head);
    parents.push_back(graph.parent(pin.node));
  }
  CHECK(parents == (std::vector<std::uint32_t>{1, 2, 3}));
}

void a_reread_keeps_the_parent_that_reached_the_split() {
  Tables tables{};
  tables.explore = [](Explorer& x) {
    if (x.resume == 4) return refused(x, x.tok);
    if (x.resume == 5) {
      CHECK(x.under(1) == 2);
      return Exit::joined;
    }
    if (x.resume == 3) x.push(2, x.here(0));
    x.push(1, x.here(0), x.tok);
    if (x.resume == 2) {
      x.pop(1, 0);
      return Exit::joined;
    }
    CHECK(!x.parted(nullptr, x.at, 0, nullptr, 0));
    return split_on(x, x.tok, 4, 2, 1);
  };
  const std::array<Frame, 1> frames{};
  CstRun tape;
  Machine text(tables, "a", tape, kNoCancel);
  resolve(text, frames, {}, text.src, token(0, text.end, 1), {}, 2, 2, 0,
          text.plan);
  CHECK(text.explored == 8);
}

void adjacent_children_and_their_siblings_keep_their_ids() {
  const std::array<Frame, 2> frames{};
  Cactus graph;
  for (unsigned round = 0; round < 2; ++round) {
    graph.clear(frames);
    const auto top = graph.base() - 1;
    auto parent = top;
    for (unsigned i = 0; i < 256; ++i)
      parent = graph.push(7, parent, {i}, 3, i + 1, {}, 0).node;
    const auto last = parent;
    for (unsigned i = 0; i < 256; ++i) {
      const auto sibling = graph.push(7, top + i, {i}, 3, i + 2, {}, 0);
      CHECK(sibling.node == last + i + 1 && graph.size() == 256 + i + 1);
    }
    for (unsigned i = 0; i < 256; ++i) {
      const auto child = graph.push(7, top + i, {i}, 3, i + 1, {}, 0);
      const auto sibling = graph.push(7, top + i, {i}, 3, i + 2, {}, 0);
      CHECK(child.node == top + i + 1 && sibling.node == last + i + 1 &&
            graph.size() == 512);
    }
    Routes routes;
    CHECK(graph.down(last, 1, &routes) == last - 1);
    CHECK(graph.down(last, 256, &routes) == top);
    CHECK(graph.kept() == 257);
    const auto kids = graph.kids({.kids = 1}, 256);
    for (unsigned i = 0; i < kids.size(); ++i) {
      CHECK(kids[i] == last - i);
      if (i == 0) continue;
      CHECK(graph.walks_from(kids[i]) != 0);
      graph.walks(kids[i], [&](auto from, auto path) {
        CHECK(from == last && path.empty());
      });
    }
  }
}

void repeated_reductions_register_each_stack_path_once() {
  const std::array<Frame, 2> frames{{{0, 0}, {1, 0}}};
  Cactus graph;
  graph.clear(frames);
  const auto shared = graph.push(1, 0, {1}, 0, Cactus::kNoHeldEnd, {}, 0).node;
  const auto a = graph.push(2, shared, {2}, 0, Cactus::kNoHeldEnd, {}, 0).node;
  const auto b = graph.push(3, shared, {2}, 0, Cactus::kNoHeldEnd, {}, 0).node;
  Routes routes;
  for (const auto top : {a, b, a, b}) CHECK(graph.down(top, 2, &routes) == 0);
  std::vector<std::uint32_t> starts;
  graph.walks(shared, [&](auto top, auto path) {
    CHECK(path.empty());
    starts.push_back(top);
  });
  CHECK(starts == (std::vector<std::uint32_t>{b, a}));

  const Tables tables{};
  CstRun tape;
  Machine text(tables, "ab", tape, kNoCancel);
  routes.propagation = Routes::Propagation::allowed;
  Explorer x(text, graph, {.node = 1, .at = text.src + 1}, {.routes = &routes});
  x.push(1, x.here(0));
  CHECK(x.parted(nullptr, x.at, 0, nullptr, 0));
  CHECK(routes.entries.size() == 3);
  if (routes.entries.size() == 3) {
    CHECK(routes.entries[0].reading.node == shared);
    CHECK(routes.entries[1].reading.node == b &&
          routes.entries[2].reading.node == a);
    const auto pin = routes.entries[1].again.pin;
    routes.follow(pin);
    CHECK(routes.head == pin && routes.tail == pin &&
          routes.pins[pin].first == shared);
    CHECK(routes.pins[pin].node == x.node && routes.pins[pin].next == kNoStack);
    CHECK(graph.push(3, 0, {2}, 0, Cactus::kNoHeldEnd, {}, 0).met);
    CHECK(graph.take_late() != kNoStack);
    graph.pinned(true);
    CHECK(graph.down(b, 2, &routes) == 1 && routes.forks.empty());
    graph.pinned(false);

    routes.follow(kNoStack);
    CHECK(graph.down<true>(b, 2, &routes) == 0 && routes.forks.size() == 2);
    const auto start = routes.head, end = routes.tail;
    CHECK(routes.pins[start].node == b && routes.pins[start].next == end &&
          routes.pins[end].node == shared);
    routes.follow(start);
    CHECK(routes.tail == start && routes.pins[start].next == kNoStack);
    routes.take(shared, shared);
    CHECK(routes.pins[start].next == routes.tail && routes.tail != end);
    routes.follow(end);
    CHECK(routes.head == start && routes.pins[start].next == end);
    routes.forks.clear();
    graph.pinned(false);
  }

  routes.entries.clear();
  x.node = 1;
  x.at = text.end;
  x.push(2, x.here(0));
  const auto member = x.node;
  const auto pins = routes.pins.size();
  CHECK(!x.parted(nullptr, text.end, 0, nullptr, 0));
  CHECK(x.node == a && routes.entries.empty() &&
        routes.propagation == Routes::Propagation::followed);
  x.push(4, x.pop(1, 1));
  CHECK(x.events == 0 && routes.head == kNoStack && routes.pins.size() == pins);
  CHECK(graph.parent(x.node) == 1 && !graph.parts());
  CHECK(graph.kids(graph.way(x.node, graph.ways(x.node)), 1).front() == member);

  x.node = 0;
  x.push(2, x.here(0));
  const auto other = x.node;
  CHECK(!x.parted(nullptr, text.end, 0, nullptr, 0));
  CHECK(x.under(1) == 0 && routes.pins.size() == pins + 1);
  x.pop(1, 1);
  CHECK(x.node == 0 && routes.pins.back().node == other);
}

void a_node_keeps_each_distinct_way_once() {
  const std::array<Frame, 1> frames{{{0, 0}}};
  Cactus graph;
  graph.clear(frames);
  const std::uint32_t node =
      graph.push(5, 0, {4}, 0, Cactus::kNoHeldEnd, {.production = 1}, 0).node;
  CHECK(
      graph.push(5, 0, {4}, 0, Cactus::kNoHeldEnd, {.production = 2}, 0).node ==
      node);
  CHECK(
      graph.push(5, 0, {4}, 0, Cactus::kNoHeldEnd, {.production = 1}, 0).node ==
      node);
  CHECK(graph.size() == 1 && graph.revision() == 1);
  std::size_t count = 0;
  for (std::uint32_t at = graph.ways(node); at != kNoStack;
       at = graph.way(node, at).next)
    ++count;
  CHECK(count == 2);
  const auto chosen = graph.ways(node);
  graph.settle(node, chosen);
  CHECK(
      graph.push(5, 0, {4}, 0, Cactus::kNoHeldEnd, {.production = 1}, 0).node ==
      node);
  CHECK(graph.size() == 1);
  CHECK(graph.way(node, graph.ways(node)).next == chosen);
}

void settling_one_node_preserves_the_other_nodes_ways() {
  const std::array<Frame, 1> frames{{{0, 0}}};
  Cactus graph;
  for (unsigned round = 0; round < 3; ++round) {
    graph.clear(frames);
    CHECK(graph.size() == 0 && graph.revision() == 0);
    std::array<std::uint32_t, 16> nodes{};
    std::array<std::array<std::uint32_t, 32>, 16> ways{}, arms{};
    const auto push = [&](unsigned node, unsigned production,
                          std::uint32_t arm) {
      return graph.push(10 + node, 0, {4}, 0, Cactus::kNoHeldEnd,
                        {.production = production + 1, .arm = arm}, 0);
    };
    for (unsigned production = 0; production < 32; ++production)
      for (unsigned node = 0; node < nodes.size(); ++node) {
        const auto arm =
            graph.choose(32 * node + production, kNoStack, kNoStack);
        const auto made = push(node, production, arm);
        if (production == 0) nodes[node] = made.node;
        CHECK(made.node == nodes[node]);
        CHECK(graph.size() == (production == 0 ? node + 1 : nodes.size()));
        ways[node][production] = graph.ways(made.node);
        if (production == 0) CHECK(ways[node][production] == 0);
        arms[node][production] = arm;
      }
    CHECK(graph.size() == nodes.size());
    const auto revision = graph.revision();
    const auto duplicateArm = graph.choose(1000, kNoStack, kNoStack);
    for (unsigned production = 0; production < 32; ++production)
      for (unsigned node = 0; node < nodes.size(); ++node) {
        const auto duplicate = push(node, production, duplicateArm);
        CHECK(duplicate.node == nodes[node] && graph.size() == nodes.size());
        CHECK(graph.ways(nodes[node]) == ways[node].back());
        CHECK(graph.way(nodes[node], ways[node][production]).arm ==
              arms[node][production]);
      }
    CHECK(graph.revision() == revision);

    const auto chosen = ways[0][0];
    graph.settle(nodes[0], chosen);
    CHECK(graph.ways(nodes[0]) == chosen &&
          graph.way(nodes[0], chosen).next == kNoStack);
    const auto neighbor = push(1, 15, duplicateArm);
    CHECK(neighbor.node == nodes[1] && graph.size() == nodes.size());
    CHECK(graph.revision() == revision);
    CHECK(graph.ways(nodes[1]) == ways[1].back());
    for (unsigned production = 0; production < 32; ++production) {
      const auto& way = graph.way(nodes[1], ways[1][production]);
      CHECK(way.production == production + 1 && way.arm == arms[1][production]);
      CHECK(way.next == (production == 0 ? kNoStack : ways[1][production - 1]));
    }

    auto head = chosen;
    for (const unsigned production : {15u, 1u, 16u}) {
      const auto arm = graph.choose(2000 + production, kNoStack, kNoStack);
      CHECK(push(0, production, arm).node == nodes[0]);
      const auto id = graph.ways(nodes[0]);
      const auto& way = graph.way(nodes[0], id);
      CHECK(id != ways[0][production] && way.production == production + 1);
      CHECK(way.arm == arm && way.next == head);
      head = id;
    }
    for (const unsigned production : {0u, 15u, 1u, 16u})
      CHECK(push(0, production, duplicateArm).node == nodes[0]);
    CHECK(graph.size() == nodes.size() && graph.revision() == revision + 3);
    CHECK(graph.ways(nodes[0]) == head);
    const auto& kept = graph.way(nodes[0], chosen);
    CHECK(kept.arm == arms[0][0] && kept.next == kNoStack);
  }
}

// Nodes alike stand together whatever their parents.
void unit_productions_are_read_from_each_nodes_parent() {
  const std::array<Frame, 3> frames{{{0, 0}, {1, 0}, {2, 0}}};
  const std::uint32_t sizes[] = {0}, symbols[] = {91};
  const std::uint32_t rows[] = {1, 2, 3}, offsets[] = {0, 2, 4, 7};
  const auto entry = [](unsigned symbol, unsigned hops) {
    return std::uint64_t{symbol} << 32 | hops;
  };
  const std::uint64_t words[] = {entry(7, 1),  entry(91, 3), entry(7, 2),
                                 entry(91, 4), entry(7, 1),  entry(20, 2),
                                 entry(91, 3)};
  Tables t;
  t.productionSize = sizes;
  t.productionSymbol = symbols;
  t.derivationOf = rows;
  t.derivationAt = offsets;
  t.derivationWord = words;
  Tables::HopCache cache{};
  CHECK(t.derivation(cache, 0, kNoProduction, 7) == 1);
  CHECK(t.derivation(cache, 0, kNoProduction, 7 + cache.size()) == 0);
  CHECK(t.derivation(cache, 0, kNoProduction, 7) == 1);
  Cactus graph;
  for (const auto production : {kNoProduction, 0u}) {
    graph.clear(frames);
    const auto push = [&](unsigned parent) {
      return graph.push(8, parent, {1}, 7, 1, {.production = production}, 0)
          .node;
    };
    const auto first = push(0), different = push(1), alike = push(2);
    CHECK(push(0) == first &&
          graph.way(first, graph.ways(first)).next == kNoStack);
    CHECK(graph.key(first) == graph.key(alike) &&
          graph.key(first) == graph.key(different));
    const auto hops = [&](auto node) {
      return graph.hops(t, cache, node, graph.way(node, graph.ways(node)));
    };
    CHECK(hops(first) == hops(alike) && hops(first) != hops(different));
    CHECK(hops(first) == (production == kNoProduction ? 1u : 3u));
    CHECK(graph.forks(first));
  }
}

void clearing_switches_between_graphs_and_canonical_stacks() {
  const std::array<Frame, 3> frames{{{0, 0}, {1, 0}, {2, 0}}};
  Cactus stacks;
  for (unsigned round = 0; round < 4; ++round) {
    stacks.clear(frames);
    for (unsigned state = 0; state < 256; ++state) {
      const auto node = stacks.intern(state, state % frames.size());
      CHECK(stacks.intern(state, state % frames.size()) == node);
      CHECK(stacks.parent(node) == state % frames.size());
      CHECK(stacks.depth(node) == state % frames.size() + 2);
    }
    stacks.clear(frames);
    for (unsigned end : {48u, 16u, 32u, 0u, 64u})
      for (unsigned state = 0; state < 96; ++state) {
        const auto node =
            stacks.push(state, 0, {end}, 0, Cactus::kNoHeldEnd, {}, 0).node;
        CHECK(stacks.push(state, 0, {end}, 0, Cactus::kNoHeldEnd, {}, 0).node ==
              node);
      }
  }
}

void nodes_alike_stand_with_the_first_made() {
  const std::array<Frame, 3> frames{{{0, 0}, {1, 0}, {2, 0}}};
  Cactus graph;
  graph.clear(frames);
  const auto push = [&](std::uint32_t parent, Cactus::Place place = {4}) {
    return graph.push(7, parent, place, 0, Cactus::kNoHeldEnd, {}, 0);
  };
  const auto a = push(0), b = push(1), c = push(2);
  CHECK(!a.met && !graph.forks(b.node));
  CHECK(b.met && c.met && graph.size() == 3);
  CHECK(graph.parent(b.node) == 1 && graph.parent(c.node) == 2);
  CHECK(graph.forks(a.node) && graph.branched());
  std::vector<std::uint32_t> with;
  graph.others(a.node, [&](auto node) { with.push_back(node); });
  CHECK(with == (std::vector<std::uint32_t>{b.node, c.node}));
  const auto again =
      graph.push(7, 1, {4}, 0, Cactus::kNoHeldEnd, {.production = 1}, 0);
  CHECK(again.node == b.node && again.met && graph.size() == 3);
  CHECK(graph.way(b.node, graph.ways(b.node)).production == 1);
  // A reading that took other tokens of no text, or stands elsewhere in the
  // indentation, stands on a node of its own.
  const auto invented = push(1, {4, 1}), indented = push(1, {4, 0, {3, 0}});
  CHECK(!invented.met && !indented.met && graph.size() == 5);
  with.clear();
  graph.others(a.node, [&](auto node) { with.push_back(node); });
  CHECK(with.size() == 2);

  const auto child = push(a.node, {5}), top = push(child.node, {6});
  CHECK(graph.forks(top.node) && graph.forks(child.node));
  const auto sibling = push(1, {5});
  CHECK(sibling.met && !graph.forks(sibling.node));
  with.clear();
  graph.others(child.node, [&](auto node) { with.push_back(node); });
  CHECK(with == std::vector{sibling.node});
  CHECK(graph.forks(top.node) && graph.first_of(sibling.node) == child.node);

  graph.round();
  graph.wait(a.node);
  graph.wait(indented.node);
  // Grow both tables while earlier readings wait on the same state and token.
  const auto probe = graph.probe(7, 0);
  for (TextOffset end = 5; end < 261; ++end) {
    graph.probe(end, 0);
    CHECK(!push(0, {end}).met);
  }
  CHECK(graph.probe(7, 0) == probe);
  CHECK(push(1, {4, 0, {3, 0}}).node == indented.node);
  CHECK(push(0).node == a.node && push(1).node == b.node &&
        push(2).node == c.node);
  CHECK(!push(1, {4, 1}).met);
  graph.round();
  CHECK(!push(0).met);
}

}  // namespace

int main() {
  the_first_shift_has_a_derivation_before_clear();
  a_node_stands_for_its_state_parent_place_and_token();
  a_state_over_many_parents_makes_a_node_each();
  a_group_only_replays_members_with_a_different_goto_state();
  a_group_replays_only_the_parents_it_added_in_order();
  a_reread_keeps_the_parent_that_reached_the_split();
  adjacent_children_and_their_siblings_keep_their_ids();
  repeated_reductions_register_each_stack_path_once();
  a_node_keeps_each_distinct_way_once();
  settling_one_node_preserves_the_other_nodes_ways();
  unit_productions_are_read_from_each_nodes_parent();
  clearing_switches_between_graphs_and_canonical_stacks();
  nodes_alike_stand_with_the_first_made();
  return cursiv::test::report("Cactus_test");
}
