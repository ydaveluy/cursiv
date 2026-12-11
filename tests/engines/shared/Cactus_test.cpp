#include <array>
#include <cstdint>
#include <map>
#include <random>
#include <tuple>
#include <vector>

#include "cursiv/Check.hpp"
#include "cursiv/engine/parser/Explorer.hpp"
#include "cursiv/engine/parser/Routes.hpp"

namespace {

using namespace cursiv;
using namespace cursiv::engine;

void the_first_shift_has_a_derivation_before_clear() {
  Cactus stacks;
  const auto leaf = stacks.push(1, kNoStack, {1}, 1, 1, {}, 0);
  const auto& way = stacks.way(stacks.ways(leaf.node));
  CHECK(leaf.node == stacks.base() && stacks.size() == 1);
  CHECK(way.production == kNoProduction && way.arm == kNoStack && way.next == kNoStack);
}

void a_node_stands_for_its_state_parent_place_and_token() {
  const std::array<Frame, 17> frames{};
  Cactus graph;
  graph.clear(frames);
  using Key = std::tuple<std::uint32_t, std::uint32_t, TextOffset, std::uint64_t, TextOffset>;
  std::map<Key, std::uint32_t> known;
  std::mt19937 random(20261118);
  for (unsigned i = 0; i < 40000; ++i) {
    const TextOffset end = 8 * (random() % 32);
    const std::uint32_t state = random() % 256;
    const std::uint32_t parent = random() % frames.size();
    const unsigned held = random() % 4;
    const std::uint64_t head = held == 0 ? 0 : std::uint64_t{end + held} << 32 | held;
    const TextOffset until = held == 0 ? Cactus::kNoHeldEnd : end + 16;
    const std::uint32_t node = graph.push(state, parent, {end}, head, until, {}, 0).node;
    const auto [at, made] = known.try_emplace(Key{state, parent, end, head, until}, node);
    CHECK(at->second == node && graph.size() == known.size());
    CHECK(graph.state(node) == state && graph.parent(node) == parent && graph.end(node) == end);
  }
  for (const auto& [key, expected] : known) {
    const auto& [state, parent, end, head, until] = key;
    CHECK(graph.push(state, parent, {end}, head, until, {}, 0).node == expected);
  }
  CHECK(graph.size() == known.size());
}

void a_state_over_many_parents_makes_a_node_each() {
  const std::array<Frame, 1> frames{{{0, 0}}};
  Cactus graph;
  graph.clear(frames);
  std::vector<std::uint32_t> parents, nodes;
  for (std::uint32_t i = 0; i < 4096; ++i)
    parents.push_back(graph.push(1000 + i, 0, {8}, 0, Cactus::kNoHeldEnd, {}, 0).node);
  for (const std::uint32_t parent : parents) {
    nodes.push_back(graph.push(7, parent, {16}, 0, Cactus::kNoHeldEnd, {}, 0).node);
    CHECK(graph.parent(nodes.back()) == parent);
  }
  CHECK(graph.size() == 2 * parents.size());
  for (std::size_t i = 0; i < parents.size(); ++i)
    CHECK(graph.push(7, parents[i], {16}, 0, Cactus::kNoHeldEnd, {}, 0).node == nodes[i]);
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
  const auto under = graph.down<false>(first, 1, &routes);
  graph.push_group(3, under, {1}, 0, Cactus::kNoHeldEnd, {.production = 0}, 1, routes);
  CHECK(routes.forks.size() == 1 && routes.pins.size() == 2);
  if (routes.forks.size() == 1) {
    const auto& pin = routes.pins[routes.forks.front()];
    CHECK(pin.first == first && pin.node == first + frames.size() - 1 && pin.parent == kNoStack);
  }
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
      CHECK(child.node == top + i + 1 && sibling.node == last + i + 1 && graph.size() == 512);
    }
  }
}

void repeated_reductions_register_each_stack_path_once() {
  const std::array<Frame, 1> frames{};
  Cactus graph;
  graph.clear(frames);
  const auto shared = graph.push(1, 0, {1}, 0, Cactus::kNoHeldEnd, {}, 0).node;
  const auto a = graph.push(2, shared, {2}, 0, Cactus::kNoHeldEnd, {}, 0).node;
  const auto b = graph.push(3, shared, {2}, 0, Cactus::kNoHeldEnd, {}, 0).node;
  Routes routes;
  for (const auto top : {a, b, a, b})
    CHECK(graph.down(top, 2, &routes) == 0);
  std::vector<std::uint32_t> starts;
  graph.walks(shared, [&](auto top, auto path) {
    CHECK(path.size() == 1 && path.front() == top);
    starts.push_back(top);
  });
  CHECK(starts == (std::vector<std::uint32_t>{b, a}));
}

void a_node_keeps_each_distinct_way_once() {
  const std::array<Frame, 1> frames{{{0, 0}}};
  Cactus graph;
  graph.clear(frames);
  const std::uint32_t node = graph.push(5, 0, {4}, 0, Cactus::kNoHeldEnd, {.production = 1}, 0).node;
  CHECK(graph.push(5, 0, {4}, 0, Cactus::kNoHeldEnd, {.production = 2}, 0).node == node);
  CHECK(graph.push(5, 0, {4}, 0, Cactus::kNoHeldEnd, {.production = 1}, 0).node == node);
  CHECK(graph.size() == 1 && graph.revision() == 1);
  std::size_t count = 0;
  for (std::uint32_t at = graph.ways(node); at != kNoStack; at = graph.way(at).next) ++count;
  CHECK(count == 2);
  const auto chosen = graph.ways(node);
  graph.settle(node, chosen);
  CHECK(graph.push(5, 0, {4}, 0, Cactus::kNoHeldEnd, {.production = 1}, 0).node == node);
  CHECK(graph.size() == 1);
  CHECK(graph.way(graph.ways(node)).next == chosen);
}

void settling_one_node_preserves_the_other_nodes_ways() {
  const std::array<Frame, 1> frames{{{0, 0}}};
  Cactus graph;
  for (unsigned round = 0; round < 3; ++round) {
    graph.clear(frames);
    CHECK(graph.size() == 0 && graph.revision() == 0);
    std::array<std::uint32_t, 16> nodes{};
    std::array<std::array<std::uint32_t, 32>, 16> ways{}, arms{};
    const auto push = [&](unsigned node, unsigned production, std::uint32_t arm) {
      return graph.push(10 + node, 0, {4}, 0, Cactus::kNoHeldEnd,
                        {.production = production + 1, .arm = arm}, 0);
    };
    for (unsigned production = 0; production < 32; ++production)
      for (unsigned node = 0; node < nodes.size(); ++node) {
        const auto arm = graph.choose(32 * node + production, kNoStack, kNoStack);
        const auto made = push(node, production, arm);
        if (production == 0) nodes[node] = made.node;
        CHECK(made.node == nodes[node]);
        CHECK(graph.size() == (production == 0 ? node + 1 : nodes.size()));
        ways[node][production] = graph.ways(made.node);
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
        CHECK(graph.way(ways[node][production]).arm == arms[node][production]);
      }
    CHECK(graph.revision() == revision);

    const auto chosen = ways[0][0];
    graph.settle(nodes[0], chosen);
    CHECK(graph.ways(nodes[0]) == chosen && graph.way(chosen).next == kNoStack);
    const auto neighbor = push(1, 15, duplicateArm);
    CHECK(neighbor.node == nodes[1] && graph.size() == nodes.size());
    CHECK(graph.revision() == revision);
    CHECK(graph.ways(nodes[1]) == ways[1].back());
    for (unsigned production = 0; production < 32; ++production) {
      const auto& way = graph.way(ways[1][production]);
      CHECK(way.production == production + 1 && way.arm == arms[1][production]);
      CHECK(way.next == (production == 0 ? kNoStack : ways[1][production - 1]));
    }

    const auto revivedArm = graph.choose(2000, kNoStack, kNoStack);
    const auto revived = push(0, 15, revivedArm);
    const auto head = graph.ways(nodes[0]);
    CHECK(revived.node == nodes[0] && graph.size() == nodes.size() &&
          graph.revision() == revision + 1);
    CHECK(head != ways[0][15] && graph.way(head).production == 16 &&
          graph.way(head).arm == revivedArm && graph.way(head).next == chosen);
    for (const unsigned production : {0u, 15u}) {
      const auto duplicate = push(0, production, duplicateArm);
      CHECK(duplicate.node == nodes[0] && graph.size() == nodes.size());
    }
    CHECK(graph.revision() == revision + 1 && graph.ways(nodes[0]) == head);
    CHECK(graph.way(head).arm == revivedArm && graph.way(head).next == chosen);
    CHECK(graph.way(chosen).arm == arms[0][0] && graph.way(chosen).next == kNoStack);
  }
}

// Nodes alike stand together whatever their parents.
void unit_productions_are_read_from_each_nodes_parent() {
  const std::array<Frame, 3> frames{{{0, 0}, {1, 0}, {2, 0}}};
  const std::uint32_t sizes[] = {0, 0}, symbols[] = {91, kNoProduction};
  const std::uint32_t rows[] = {1, 2, 3}, offsets[] = {0, 2, 4, 7};
  const auto entry = [](unsigned symbol, unsigned hops) { return std::uint64_t{symbol} << 32 | hops; };
  const std::uint64_t words[] = {entry(7, 1), entry(91, 3), entry(7, 2), entry(91, 4),
                                 entry(7, 1), entry(20, 2), entry(91, 3)};
  Tables t;
  t.productionSize = sizes;
  t.productionSymbol = symbols;
  t.derivationOf = rows;
  t.derivationAt = offsets;
  t.derivationWord = words;
  Cactus graph;
  for (const auto production : {kNoProduction, 0u}) {
    graph.clear(frames);
    const auto push = [&](unsigned parent) {
      return graph.push(8, parent, {1}, 7, 1, {.production = production}, 0).node;
    };
    const auto first = push(0), different = push(1), alike = push(2);
    CHECK(push(0) == first && graph.way(graph.ways(first)).next == kNoStack);
    CHECK(graph.key(first) == graph.key(alike) && graph.key(first) == graph.key(different));
    CHECK(graph.hops(t, first, production) == graph.hops(t, alike, production));
    CHECK(graph.hops(t, first, production) != graph.hops(t, different, production));
    CHECK(graph.hops(t, first, production) == (production == kNoProduction ? 1u : 3u));
    CHECK(graph.hops(t, first, 1) == 0);
    CHECK(graph.forks(first));
  }
  CHECK(graph.hops(t, 0, 0) == 0);
  CHECK(graph.hops(t, 2, 0) == 4);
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
        const auto node = stacks.push(state, 0, {end}, 0, Cactus::kNoHeldEnd, {}, 0).node;
        CHECK(stacks.push(state, 0, {end}, 0, Cactus::kNoHeldEnd, {}, 0).node == node);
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
  const auto again = push(1);
  CHECK(again.node == b.node && again.met && graph.size() == 3);
  // A reading that took other tokens of no text, or stands elsewhere in the
  // indentation, stands on a node of its own.
  const auto invented = push(1, {4, 1}), indented = push(1, {4, 0, {3, 0}});
  CHECK(!invented.met && !indented.met && graph.size() == 5);
  with.clear();
  graph.others(a.node, [&](auto node) { with.push_back(node); });
  CHECK(with.size() == 2);
}

}  // namespace

int main() {
  the_first_shift_has_a_derivation_before_clear();
  a_node_stands_for_its_state_parent_place_and_token();
  a_state_over_many_parents_makes_a_node_each();
  a_group_only_replays_members_with_a_different_goto_state();
  adjacent_children_and_their_siblings_keep_their_ids();
  repeated_reductions_register_each_stack_path_once();
  a_node_keeps_each_distinct_way_once();
  settling_one_node_preserves_the_other_nodes_ways();
  unit_productions_are_read_from_each_nodes_parent();
  clearing_switches_between_graphs_and_canonical_stacks();
  nodes_alike_stand_with_the_first_made();
  return cursiv::test::report("Cactus_test");
}
