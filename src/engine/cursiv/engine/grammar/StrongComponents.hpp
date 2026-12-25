// The strongly connected components of a graph, by an iterative Tarjan. The
// graph is in compressed rows: the edges of vertex `v` are `edges[starts[v]]`
// up to `edges[starts[v + 1]]`, and an edge to no vertex is none.
#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <unordered_map>
#include <vector>

namespace cursiv::engine {

// Visit each component after every component it depends on.
template <class Visit>
constexpr void strong_components(std::span<const std::uint32_t> starts,
                                 std::span<const std::uint32_t> edges,
                                 Visit visit) {
  constexpr auto none = ~std::uint32_t{};
  const std::size_t n = starts.empty() ? 0 : starts.size() - 1;
  std::vector<std::uint32_t> found(n, none), low(n, none);
  std::vector<std::uint32_t> stack, path, next;
  std::uint32_t clock = 0;
  const auto enter = [&](std::uint32_t v) {
    found[v] = low[v] = clock++;
    stack.push_back(v);
    path.push_back(v);
    next.push_back(starts[v]);
  };
  for (std::uint32_t root = 0; root < n; ++root) {
    if (found[root] != none) continue;
    enter(root);
    while (!path.empty()) {
      const std::uint32_t v = path.back();
      if (next.back() != starts[v + 1]) {
        const std::uint32_t w = edges[next.back()++];
        if (w >= n) continue;
        if (found[w] == none)
          enter(w);
        else if (low[w] != none && found[w] < low[v])
          low[v] = found[w];
        continue;
      }
      path.pop_back();
      next.pop_back();
      if (!path.empty() && low[v] < low[path.back()]) low[path.back()] = low[v];
      if (low[v] != found[v]) continue;
      auto first = stack.size();
      do {
        low[stack[--first]] = none;
      } while (stack[first] != v);
      visit(std::span<const std::uint32_t>(stack).subspan(first));
      stack.resize(first);
    }
  }
}

// Memoize the flags reachable from each vertex. A cycle also contributes
// `cyclic`. The cache holds local indices until a component is complete.
template <class Visit>
std::uint8_t reached_flags(
    std::unordered_map<std::uint32_t, std::uint32_t>& cache, std::uint32_t root,
    std::uint8_t cyclic, Visit visit) {
  constexpr std::uint32_t kReady = 1u << 31;
  if (const auto [it, fresh] = cache.try_emplace(root, 0); !fresh)
    return static_cast<std::uint8_t>(it->second);
  struct Node {
    std::uint32_t id;
    std::uint8_t flags = 0;
  };
  std::vector<Node> nodes{{root}};
  std::vector<std::uint32_t> starts{0}, edges;
  for (std::size_t i = 0; i < nodes.size(); ++i) {
    std::uint8_t flags = 0;
    const auto child = [&](std::uint32_t id) {
      const auto [it, fresh] = cache.try_emplace(id, nodes.size());
      if (fresh) nodes.push_back({id});
      if (it->second & kReady)
        flags |= static_cast<std::uint8_t>(it->second);
      else
        edges.push_back(it->second);
    };
    flags |= visit(nodes[i].id, child);
    nodes[i].flags = flags;
    starts.push_back(static_cast<std::uint32_t>(edges.size()));
  }
  strong_components(starts, edges, [&](auto group) {
    std::uint8_t flags = group.size() > 1 ? cyclic : 0;
    for (const auto v : group) {
      flags |= nodes[v].flags;
      for (auto k = starts[v]; k < starts[v + 1]; ++k)
        flags |= edges[k] == v ? cyclic : nodes[edges[k]].flags;
    }
    for (const auto v : group) {
      nodes[v].flags = flags;
      cache.at(nodes[v].id) = kReady | flags;
    }
  });
  return nodes.front().flags;
}

}  // namespace cursiv::engine
