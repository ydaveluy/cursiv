#include "cursiv/engine/parser/Explorer.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <random>
#include <tuple>
#include <vector>

#include "cursiv/Check.hpp"
#include "cursiv/engine/parser/Routes.hpp"
#include "cursiv/engine/parser/Tables.hpp"

namespace {

using namespace cursiv;
using namespace cursiv::engine;

void the_first_shift_has_a_derivation_before_clear() {
  Cactus stacks;
  const auto leaf = stacks.push(1, kNoStack, {1}, 1, 1, {});
  const auto& way = stacks.way(leaf.node, stacks.ways(leaf.node));
  CHECK(leaf.node == stacks.base() && stacks.size() == 1);
  CHECK(way.production == kNoProduction && way.arm == kNoStack &&
        stacks.next_way(stacks.ways(leaf.node)) == kNoStack);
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
        graph.push(state, parent, {end}, head, until, {}).node;
    const auto [at, made] =
        known.try_emplace(Key{state, parent, end, head, until}, node);
    CHECK(at->second == node && graph.size() == known.size());
    CHECK(graph.state(node) == state && graph.parent(node) == parent &&
          graph.end(node) == end);
  }
  for (const auto& [key, expected] : known) {
    const auto& [state, parent, end, head, until] = key;
    CHECK(graph.push(state, parent, {end}, head, until, {}).node == expected);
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
        graph.push(1000 + i, 0, {8}, 0, Cactus::kNoHeldEnd, {}).node);
  for (const std::uint32_t parent : parents) {
    nodes.push_back(
        graph.push(7, parent, {16}, 0, Cactus::kNoHeldEnd, {}).node);
    CHECK(graph.parent(nodes.back()) == parent);
  }
  CHECK(graph.size() == 2 * parents.size());
  for (std::size_t i = 0; i < parents.size(); ++i)
    CHECK(graph.push(7, parents[i], {16}, 0, Cactus::kNoHeldEnd, {}).node ==
          nodes[i]);
  CHECK(graph.size() == 2 * parents.size());
}

void adjacent_children_and_their_siblings_keep_their_ids() {
  const std::array<Frame, 2> frames{};
  Cactus graph;
  for (unsigned round = 0; round < 2; ++round) {
    graph.clear(frames);
    const auto top = graph.base() - 1;
    auto parent = top;
    for (unsigned i = 0; i < 256; ++i)
      parent = graph.push(7, parent, {i}, 3, i + 1, {}).node;
    const auto last = parent;
    for (unsigned i = 0; i < 256; ++i) {
      const auto sibling = graph.push(7, top + i, {i}, 3, i + 2, {});
      CHECK(sibling.node == last + i + 1 && graph.size() == 256 + i + 1);
    }
    for (unsigned i = 0; i < 256; ++i) {
      const auto child = graph.push(7, top + i, {i}, 3, i + 1, {});
      const auto sibling = graph.push(7, top + i, {i}, 3, i + 2, {});
      CHECK(child.node == top + i + 1 && sibling.node == last + i + 1 &&
            graph.size() == 512);
    }
    Routes routes;
    CHECK(graph.down(last, 1, &routes) == last - 1);
    CHECK(graph.down(last, 256, &routes) == top);
    CHECK(graph.kept() == 257);
    const auto kids = graph.kids({.kids = 1, .count = 256});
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

void a_node_keeps_each_distinct_way_once() {
  const std::array<Frame, 1> frames{{{0, 0}}};
  Cactus graph;
  graph.clear(frames);
  const std::uint32_t node =
      graph.push(5, 0, {4}, 0, Cactus::kNoHeldEnd, {.production = 1}).node;
  CHECK(graph.push(5, 0, {4}, 0, Cactus::kNoHeldEnd, {.production = 2}).node ==
        node);
  CHECK(graph.push(5, 0, {4}, 0, Cactus::kNoHeldEnd, {.production = 1}).node ==
        node);
  CHECK(graph.size() == 1 && graph.revision() == 1);
  std::size_t count = 0;
  for (std::uint32_t at = graph.ways(node); at != kNoStack;
       at = graph.next_way(at))
    ++count;
  CHECK(count == 2);
  const auto chosen = graph.ways(node);
  graph.settle(node, chosen);
  CHECK(graph.push(5, 0, {4}, 0, Cactus::kNoHeldEnd, {.production = 1}).node ==
        node);
  CHECK(graph.size() == 1);
  CHECK(graph.next_way(graph.ways(node)) == chosen);
}

void settling_one_node_preserves_the_other_nodes_ways() {
  const std::array<Frame, 1> frames{{{0, 0}}};
  Cactus graph;
  for (const unsigned selected : {0u, 7u, 31u}) {
    graph.clear(frames);
    CHECK(graph.size() == 0 && graph.revision() == 0);
    std::array<std::uint32_t, 16> nodes{};
    std::array<std::array<std::uint32_t, 32>, 16> ways{}, arms{};
    const auto push = [&](unsigned node, unsigned production,
                          std::uint32_t arm) {
      return graph.push(10 + node, 0, {4}, 0, Cactus::kNoHeldEnd,
                        {.production = production + 1, .arm = arm});
    };
    for (unsigned production = 0; production < 32; ++production)
      for (unsigned node = 0; node < nodes.size(); ++node) {
        const auto arm = graph.choose(32 * node + production, kNoStack);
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
    const auto duplicateArm = graph.choose(1000, kNoStack);
    for (unsigned production = 0; production < 32; ++production)
      for (unsigned node = 0; node < nodes.size(); ++node) {
        const auto duplicate = push(node, production, duplicateArm);
        CHECK(duplicate.node == nodes[node] && graph.size() == nodes.size());
        CHECK(graph.ways(nodes[node]) == ways[node].back());
        CHECK(graph.way(nodes[node], ways[node][production]).arm ==
              arms[node][production]);
      }
    CHECK(graph.revision() == revision);

    const auto chosen = ways[0][selected];
    graph.settle(nodes[0], chosen);
    CHECK(graph.ways(nodes[0]) == chosen && graph.next_way(chosen) == kNoStack);
    const auto neighbor = push(1, 15, duplicateArm);
    CHECK(neighbor.node == nodes[1] && graph.size() == nodes.size());
    CHECK(graph.revision() == revision);
    CHECK(graph.ways(nodes[1]) == ways[1].back());
    for (unsigned production = 0; production < 32; ++production) {
      const auto& way = graph.way(nodes[1], ways[1][production]);
      CHECK(way.production == production + 1 && way.arm == arms[1][production]);
      CHECK(graph.next_way(ways[1][production]) ==
            (production == 0 ? kNoStack : ways[1][production - 1]));
    }

    auto head = chosen;
    for (const unsigned production : {15u, 1u, 16u}) {
      const auto arm = graph.choose(2000 + production, kNoStack);
      CHECK(push(0, production, arm).node == nodes[0]);
      const auto id = graph.ways(nodes[0]);
      const auto& way = graph.way(nodes[0], id);
      CHECK(id != ways[0][production] && way.production == production + 1);
      CHECK(way.arm == arm && graph.next_way(id) == head);
      head = id;
    }
    for (const unsigned production : {selected, 15u, 1u, 16u})
      CHECK(push(0, production, duplicateArm).node == nodes[0]);
    CHECK(graph.size() == nodes.size() && graph.revision() == revision + 3);
    CHECK(graph.ways(nodes[0]) == head);
    const auto& kept = graph.way(nodes[0], chosen);
    CHECK(kept.arm == arms[0][selected] && graph.next_way(chosen) == kNoStack);
  }
}

// Nodes alike stand together whatever their parents.
void unit_productions_are_read_from_each_nodes_parent() {
  const std::array<Frame, 3> frames{{{0, 0}, {1, 0}, {2, 0}}};
  const std::uint32_t at[] = {0, 0}, symbols[] = {91};
  const std::uint32_t rows[] = {1, 2, 3}, offsets[] = {0, 0, 2, 4, 7};
  const auto entry = [](unsigned symbol, unsigned hops) {
    return std::uint64_t{symbol} << 32 | hops;
  };
  const std::uint64_t words[] = {entry(7, 1),  entry(91, 3), entry(7, 2),
                                 entry(91, 4), entry(7, 1),  entry(20, 2),
                                 entry(91, 3)};
  Tables t;
  t.symbolAt = at;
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
      return graph.push(8, parent, {1}, 7, 1, {.production = production}).node;
    };
    const auto first = push(0), different = push(1), alike = push(2);
    CHECK(push(0) == first && graph.next_way(graph.ways(first)) == kNoStack);
    for (auto node : {alike, different}) {
      const auto a = graph.stand(first), b = graph.stand(node);
      CHECK(a.state == b.state && a.at == b.at && a.invented == b.invented &&
            a.held == b.held && a.heldEnd == b.heldEnd);
    }
    const auto hops = [&](auto node) {
      return graph.hops(t, cache, node,
                        graph.way(node, graph.ways(node)).production);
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
      CHECK(stacks.state(node) == state);
      const auto child = stacks.intern(state, node);
      CHECK(stacks.parent(child) == node);
      CHECK(stacks.probe(state, node) == child);
      CHECK(stacks.intern(state, node) == child);
    }
    stacks.clear(frames);
    for (unsigned end : {48u, 16u, 32u, 0u, 64u})
      for (unsigned state = 0; state < 96; ++state) {
        const auto node =
            stacks.push(state, 0, {end}, 0, Cactus::kNoHeldEnd, {}).node;
        CHECK(stacks.push(state, 0, {end}, 0, Cactus::kNoHeldEnd, {}).node ==
              node);
      }
  }
}

void nodes_alike_stand_with_the_first_made() {
  const std::array<Frame, 3> frames{{{0, 0}, {1, 0}, {2, 0}}};
  Cactus graph;
  graph.clear(frames);
  const auto push = [&](std::uint32_t parent, Cactus::Place place = {4}) {
    return graph.push(7, parent, place, 0, Cactus::kNoHeldEnd, {});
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
      graph.push(7, 1, {4}, 0, Cactus::kNoHeldEnd, {.production = 1});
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
  adjacent_children_and_their_siblings_keep_their_ids();
  a_node_keeps_each_distinct_way_once();
  settling_one_node_preserves_the_other_nodes_ways();
  unit_productions_are_read_from_each_nodes_parent();
  clearing_switches_between_graphs_and_canonical_stacks();
  nodes_alike_stand_with_the_first_made();
  return cursiv::test::report("Explorer_test");
}
