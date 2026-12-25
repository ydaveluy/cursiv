// A cache of the whole workspace: emptied by an update, or at a state.

#include "cursiv/utils/WorkspaceCache.hpp"

#include <chrono>
#include <cstddef>
#include <optional>
#include <string_view>
#include <thread>

#include "cursiv/Check.hpp"
#include "cursiv/services/CoreServices.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/utils/SimpleCache.hpp"
#include "cursiv/workspace/DefaultDocumentBuilder.hpp"
#include "cursiv/workspace/DocumentBuilder.hpp"
#include "cursiv/workspace/DocumentState.hpp"
#include "cursiv/workspace/IndexManager.hpp"
#include "cursiv/workspace/WorkspaceLock.hpp"
#include "support/Builds.hpp"
#include "support/WorkspaceWorld.hpp"

namespace {

using World = support::CoreWorkspace;

void a_workspace_value_uses_the_same_invalidation_lifecycle() {
  World world;
  world.built("file:///a.ws", "datatype A\n");
  cursiv::WorkspaceCache<int> unstaged(world.shared);
  cursiv::WorkspaceCache<int> linked(world.shared,
                                     cursiv::DocumentState::Linked);
  int first = 0, second = 0;
  const auto a = [&] { return ++first; };
  const auto b = [&] { return ++second; };
  CHECK(unstaged.get(a) == 1);
  CHECK(linked.get(b) == 1);
  world.shared.documentBuilder->build({}, cursiv::kNoCancel);
  CHECK(unstaged.get(a) == 2);
  CHECK(linked.get(b) == 2);
  const std::string_view changed[] = {"file:///a.ws"};
  world.shared.documentBuilder->update(changed, {}, cursiv::kNoCancel);
  CHECK(unstaged.get(a) == 3);
  CHECK(linked.get(b) == 3);
  world.shared.documentBuilder->update({}, changed, cursiv::kNoCancel);
  CHECK(unstaged.get(a) == 4);
  CHECK(linked.get(b) == 4);
}

// Value-only caches do not ask their answer to be hashable. In particular,
// constructing the default std::hash for this ordinary aggregate is disabled.
struct UnhashedValue {
  int number;
};

void single_value_caches_do_not_require_hashable_values() {
  World world;
  cursiv::SimpleCache<UnhashedValue> simple;
  cursiv::WorkspaceCache<UnhashedValue> workspace(world.shared);
  const auto provider = [] { return UnhashedValue{42}; };
  CHECK(simple.get(provider).number == 42);
  simple.withValue(
      provider, [](const UnhashedValue& value) { CHECK(value.number == 42); });
  CHECK(workspace.get(provider).number == 42);
  workspace.withValue(
      provider, [](const UnhashedValue& value) { CHECK(value.number == 42); });
}

// Without an eviction state, any reported update empties the workspace cache.
void a_stateless_workspace_cache_empties_on_any_update() {
  World world;
  world.built("file:///a.ws", "datatype A\n");
  cursiv::WorkspaceCache<int, int> cache(world.shared);
  int computed = 0;
  const auto provider = [&] { return ++computed; };
  CHECK(cache.get(1, provider) == 1);
  const std::string_view changed[] = {"file:///a.ws"};
  world.shared.documentBuilder->update(changed, {}, cursiv::kNoCancel);
  CHECK(cache.get(1, provider) == 2);  // the update emptied it
}

// With an eviction state, a change empties the cache as the document goes back
// and when the rebuild reaches that state, and a deletion when it is reported
// (a deleted document reaches no state). The two variants below tell the
// staged mode from the stateless one.
void a_staged_workspace_cache_empties_at_its_state() {
  World world;
  world.built("file:///a.ws", "datatype A\n");
  cursiv::WorkspaceCache<int, int> cache(world.shared,
                                         cursiv::DocumentState::Linked);
  int computed = 0;
  const auto provider = [&] { return ++computed; };
  CHECK(cache.get(1, provider) == 1);
  const std::string_view changed[] = {"file:///a.ws"};
  world.shared.documentBuilder->update(changed, {}, cursiv::kNoCancel);
  CHECK(cache.get(1, provider) == 2);
  (void)cache.get(1, provider);
  const std::string_view gone[] = {"file:///a.ws"};
  world.shared.documentBuilder->update({}, gone, cursiv::kNoCancel);
  CHECK(cache.get(1, provider) == 3);
}

// A read at a state comes after every listener of that state, so it finds the
// cache emptied, for a new document too.
void a_read_at_the_state_finds_the_cache_emptied() {
  World world;
  world.built("file:///a.ws", "datatype A\n");
  auto& builder = *world.shared.documentBuilder;
  auto& lock = *world.shared.workspaceLock;
  constexpr auto kState = cursiv::DocumentState::IndexedContent;
  std::optional<cursiv::WorkspaceCache<std::size_t>> cache;
  const auto exported = [&] {
    return cache->get([&] {
      std::size_t count = 0;
      (void)world.shared.indexManager->visitElements(
          nullptr, {}, [&](const auto&) { return ++count != 0; });
      return count;
    });
  };
  std::optional<std::size_t> seen;
  std::thread reader;
  // Told before the cache.
  const support::Listening listening(
      builder, {.buildPhase = [&](auto reached, auto) {
        if (reached != kState) return;
        reader = std::thread(
            [&] { seen = lock.readAt(kState, exported, cursiv::kNoCancel); });
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
      }});
  cache.emplace(world.shared, kState);
  CHECK(exported() == 1);
  lock.write([&](const cursiv::CancellationToken& token) {
    cursiv::Document* const b = world.add("file:///b.ws", "datatype B\n");
    builder.build({&b, 1}, token);
  });
  reader.join();
  CHECK(seen == 2);
}

}  // namespace

int main() {
  a_workspace_value_uses_the_same_invalidation_lifecycle();
  single_value_caches_do_not_require_hashable_values();
  a_stateless_workspace_cache_empties_on_any_update();
  a_staged_workspace_cache_empties_at_its_state();
  a_read_at_the_state_finds_the_cache_emptied();
  return cursiv::test::report("WorkspaceCache_test");
}
