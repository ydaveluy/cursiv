#include "cursiv/engine/parser/Routes.hpp"

#include <array>
#include <cstdint>
#include <vector>

#include "cursiv/Check.hpp"
#include "cursiv/engine/parser/Explorer.hpp"
#include "cursiv/engine/parser/Machine.hpp"
#include "cursiv/engine/parser/Tables.hpp"
#include "cursiv/utils/Cancellation.hpp"

namespace {

using namespace cursiv;
using namespace cursiv::engine;

void a_group_only_replays_members_with_a_different_goto_state() {
  std::array<Frame, 32> frames{};
  frames.back().state = 1;
  Cactus graph;
  graph.clear(frames);
  for (std::uint32_t i = 0; i < frames.size(); ++i)
    graph.push(2, i, {1}, 0, Cactus::kNoHeldEnd, {});
  Routes routes;
  const auto first = graph.base();
  const auto middle = graph.push(5, first, {1}, 0, Cactus::kNoHeldEnd, {}).node;
  const auto top = graph.push(6, middle, {1}, 0, Cactus::kNoHeldEnd, {}).node;
  const Tables tables{};
  CstRun tape;
  Machine text(tables, "a", tape, kNoCancel);
  Routes probe;
  CHECK(graph.down(top, 1, &probe, false) == middle);
  CHECK(graph.down(top, 2, &probe, false) == first);
  CHECK(probe.forks.empty() && !graph.parts() && graph.kept() == 0);
  CHECK(graph.down(top, 3, &probe, false) == 0);
  CHECK(probe.top == top && probe.forks.size() == frames.size() - 1);
  if (!probe.forks.empty()) {
    probe.follow(probe.forks.back());
    CHECK(graph.down(top, 3, &probe, false) == frames.size() - 1);
  }
  CHECK(graph.kept() == 0);
  graph.pinned(false);

  // The lower fork shares a reduction only on the original path through the
  // upper one.
  const auto other = graph.push(7, first, {1}, 0, Cactus::kNoHeldEnd, {}).node;
  const auto upper = graph.push(6, other, {1}, 0, Cactus::kNoHeldEnd, {}).node;
  Explorer x(text, graph, {.node = top, .at = text.end}, {.routes = &routes});
  x.pop(3);
  x.push(3, 0);
  CHECK(graph.size() == 2 * frames.size() + 3);
  graph.others(x.node, [&](auto sibling) {
    const auto kids = graph.kids(graph.way(sibling, graph.ways(sibling)));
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
    x.arm = graph.choose(1, kNoStack);
    x.pop(3);
    x.push(4, 0);
    CHECK(graph.parent(x.node) == frames.size() - 1);
    const auto kids = graph.kids(graph.way(x.node, graph.ways(x.node)));
    CHECK(kids[0] == top && kids[1] == middle && kids[2] == pin.node);
    CHECK(x.events == Explorer::kParted && routes.arm != kNoStack);

    routes.follow(routes.forks.front());
    routes.forks.clear();
    graph.pinned(true);
    x.node = top;
    x.pop(3);
    x.push(9, 0);
    CHECK(routes.forks.size() == frames.size() - 1);
    const auto path = graph.kids(graph.way(x.node, graph.ways(x.node)));
    CHECK(path[0] == upper && path[1] == other && path[2] == first);
  }
}

void a_group_replays_only_the_parents_it_added_in_order() {
  const std::array<Frame, 4> frames{};
  Cactus graph;
  graph.clear(frames);
  Routes routes;
  const auto head = graph.push(2, 0, {1}, 0, Cactus::kNoHeldEnd, {}).node;
  CHECK(graph.down(head, 1, &routes) == 0);
  const auto top = head + 1;
  for (auto parent : {1u, 2u, 0u, 3u})
    graph.push(1, parent, {1}, 0, Cactus::kNoHeldEnd, {});
  const Tables tables{};
  CstRun tape;
  Machine text(tables, "a", tape, kNoCancel);
  Explorer x(text, graph, {.node = top, .at = text.end}, {.routes = &routes});
  x.pop(1);
  x.push(2, 0);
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

void a_closed_stack_is_joined_by_no_other() {
  const std::array<Frame, 2> frames{};
  Cactus graph;
  graph.clear(frames);
  const auto push = [&](std::uint32_t state, std::uint32_t parent) {
    return graph.push(state, parent, {1}, 0, Cactus::kNoHeldEnd, {}).node;
  };
  const auto fork = push(1, 0), member = push(1, 1);
  const auto top = push(2, fork);
  const auto alone = graph.alone(top, member);
  CHECK(alone != top && graph.state(alone) == graph.state(top));
  CHECK(graph.state(graph.parent(alone)) == 1 &&
        graph.parent(graph.parent(alone)) == 1);
  CHECK(!graph.whole(top) && graph.whole(alone));
  graph.close(top);
  CHECK(graph.whole(top) && graph.whole(fork) && graph.whole(member));
  const auto other = push(1, top);
  CHECK(graph.first_of(other) == other && !graph.whole(other));
  graph.round();
  CHECK(graph.whole(other));
}

void repeated_reductions_register_each_stack_path_once() {
  const std::array<Frame, 2> frames{{{0, 0}, {1, 0}}};
  Cactus graph;
  graph.clear(frames);
  const auto shared = graph.push(1, 0, {1}, 0, Cactus::kNoHeldEnd, {}).node;
  const auto a = graph.push(2, shared, {2}, 0, Cactus::kNoHeldEnd, {}).node;
  const auto b = graph.push(3, shared, {2}, 0, Cactus::kNoHeldEnd, {}).node;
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
  Explorer x(text, graph, {.node = 1, .at = text.src + 1}, {.routes = &routes});
  x.here();
  x.push(1, 0);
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
    CHECK(graph.push(3, 0, {2}, 0, Cactus::kNoHeldEnd, {}).met);
    CHECK(graph.take_late() != kNoStack);
    graph.pinned(true);
    CHECK(graph.down(b, 2, &routes) == 1 && routes.forks.empty());
    graph.pinned(false);

    routes.follow(kNoStack);
    routes.take(b, b);
    routes.take(shared, shared);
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
  x.here();
  x.push(2, 0);
  const auto member = x.node;
  const auto pins = routes.pins.size();
  CHECK(!x.parted(nullptr, text.end, 0, nullptr, 0));
  CHECK(x.node == a && routes.entries.empty());
  x.pop(1);
  x.push(4, 1);
  CHECK(x.events == 0 && routes.head == kNoStack && routes.pins.size() == pins);
  CHECK(graph.parent(x.node) == 1 && !graph.parts());
  CHECK(graph.kids(graph.way(x.node, graph.ways(x.node))).front() == member);

  x.node = 0;
  x.here();
  x.push(2, 0);
  CHECK(!x.parted(nullptr, text.end, 0, nullptr, 0));
  x.pop(1);
  CHECK(x.node == 0 && routes.pins.size() == pins);
}

void the_way_followed_links_its_pins_forward() {
  Routes routes;
  const auto first = routes.pin(4, 3, kNoStack);
  const auto second = routes.pin(6, 5, first), other = routes.pin(7, 5, first);
  for (const auto last : {second, other}) {
    routes.follow(last);
    CHECK(routes.head == first && routes.tail == last &&
          routes.pins[first].next == last &&
          routes.pins[last].next == kNoStack);
  }
  routes.follow(first);
  CHECK(routes.tail == first && routes.pins[first].next == kNoStack);
  routes.follow(kNoStack);
  CHECK(routes.head == kNoStack && routes.tail == kNoStack);
}

}  // namespace

int main() {
  a_group_only_replays_members_with_a_different_goto_state();
  a_group_replays_only_the_parents_it_added_in_order();
  a_closed_stack_is_joined_by_no_other();
  repeated_reductions_register_each_stack_path_once();
  the_way_followed_links_its_pins_forward();
  return cursiv::test::report("Routes_test");
}
