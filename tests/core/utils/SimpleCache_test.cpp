// A cache with a key and one without: a hit never recomputes, and `clear`
// starts over.

#include "cursiv/utils/SimpleCache.hpp"

#include <atomic>
#include <barrier>
#include <chrono>
#include <cstddef>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "cursiv/Check.hpp"
#include "cursiv/utils/FunctionRef.hpp"
#include "support/PendingTables.hpp"
#include "support/Throws.hpp"

namespace {

// The one question: a miss computes, a hit never does, `clear` starts over.
void a_hit_never_recomputes() {
  cursiv::SimpleCache<int, std::string> cache;
  int computed = 0;
  const auto provider = [&] {
    ++computed;
    return std::string("v") + std::to_string(computed);
  };
  CHECK(cache.get(1, provider) == "v1");
  CHECK(cache.get(1, provider) == "v1");
  CHECK(computed == 1);
  cache.clear();
  CHECK(cache.get(1, provider) == "v2");
  CHECK(computed == 2);
}

// A clear of an empty cache costs nothing however large its room, as every
// document of a build may clear it.
void clearing_an_empty_cache_costs_nothing() {
  cursiv::SimpleCache<int, int> keyed;
  for (int k = 0; k < (1 << 17); ++k) (void)keyed.get(k, [k] { return k; });
  keyed.clear();
  const auto start = std::chrono::steady_clock::now();
  for (int i = 0; i < 40000; ++i) keyed.clear();
  CHECK(std::chrono::steady_clock::now() - start <
        std::chrono::milliseconds(500));
}

// A value that counts its copies, to tell how often a fill copies the cache's
// table.
struct Counted {
  int value = 0;
  static inline std::size_t copies = 0;
  Counted() = default;
  explicit Counted(int v) : value(v) {}
  Counted(const Counted& other) : value(other.value) { ++copies; }
  Counted(Counted&& other) noexcept = default;
  Counted& operator=(const Counted&) = default;
  Counted& operator=(Counted&&) noexcept = default;
};

// Filling a cache key by key costs a constant number of copies a key: a copy
// of the whole table at each miss would make a workspace-wide cache quadratic.
void filling_the_cache_is_linear() {
  constexpr int kKeys = 2000;
  cursiv::SimpleCache<int, Counted> cache;
  Counted::copies = 0;
  for (int k = 0; k < kKeys; ++k)
    CHECK(cache.get(k, [k] { return Counted(k); }).value == k);
  CHECK(Counted::copies < 40u * kKeys);
  for (int k = 0; k < kKeys; ++k)
    CHECK(cache.get(k, [] { return Counted(-1); }).value == k);
}

void a_provider_can_fill_another_key() {
  cursiv::SimpleCache<int, int> cache;
  CHECK(cache.get(1, [&] { return cache.get(2, [] { return 3; }) + 4; }) == 7);
  CHECK(cache.get(2, [] { return 0; }) == 3);
}

// The rules of a provider, for the cache with a key and for the one without:
// each test takes the key to ask for, or nothing.
template <class... Key>
void a_provider_can_reenter_the_cache(Key... key) {
  cursiv::SimpleCache<Key..., int> cache;
  CHECK(cache.get(key..., [&] {
    return cache.get(key..., [] { return 5; }) + 1;
  }) == 5);
  CHECK(cache.get(key..., [] { return 0; }) == 5);
}

template <class... Key>
void concurrent_providers_do_not_wait_on_each_other(Key... key) {
  cursiv::SimpleCache<Key..., int> cache;
  std::barrier entered(4);
  std::atomic<int> calls{0};
  std::atomic<int> wrong{0};
  std::vector<std::thread> threads;
  for (int i = 0; i < 4; ++i)
    threads.emplace_back([&] {
      const int value = cache.get(key..., [&] {
        ++calls;
        entered.arrive_and_wait();
        return 42;
      });
      if (value != 42) ++wrong;
    });
  for (auto& thread : threads) thread.join();
  CHECK(calls.load() == 4);
  CHECK(wrong.load() == 0);
}

template <class... Key>
void a_provider_a_clear_overtakes_stores_nothing(Key... key) {
  cursiv::SimpleCache<Key..., int> cache;
  CHECK(cache.get(key..., [&] {
    cache.clear();
    return 1;
  }) == 1);
  CHECK(cache.get(key..., [] { return 2; }) == 2);
}

template <class... Key>
void an_evicted_provider_does_not_replace_the_new_generation(Key... key) {
  cursiv::SimpleCache<Key..., int> cache;
  std::barrier entered(2);
  std::barrier resume(2);
  int previous = 0;
  std::thread provider([&] {
    previous = cache.get(key..., [&] {
      entered.arrive_and_wait();
      resume.arrive_and_wait();
      return 1;
    });
  });
  entered.arrive_and_wait();
  cache.clear();
  CHECK(cache.get(key..., [] { return 2; }) == 2);
  resume.arrive_and_wait();
  provider.join();
  CHECK(previous == 1);
  CHECK(cache.get(key..., [] { return 3; }) == 2);
}

template <class... Key>
void a_failed_provider_can_be_retried(Key... key) {
  cursiv::SimpleCache<Key..., int> cache;
  CHECK(support::throws<std::runtime_error>([&] {
    (void)cache.get(key...,
                    []() -> int { throw std::runtime_error("provider"); });
  }));
  CHECK(cache.get(key..., [] { return 42; }) == 42);
}

// A value memo has no key, and nullptr is a computed answer rather than a
// miss. Consumers borrow the owning value without a copy/reference count.
void a_value_cache_keeps_null_and_borrows_without_copying() {
  cursiv::SimpleCache<const int*> empty;
  int computed = 0;
  const auto null = [&]() -> const int* {
    ++computed;
    return nullptr;
  };
  CHECK(empty.get(null) == nullptr);
  empty.withValue(null, [&](const int* value) { CHECK(value == nullptr); });
  CHECK(computed == 1);
  empty.clear();
  CHECK(empty.get(null) == nullptr);
  CHECK(computed == 2);

  cursiv::SimpleCache<std::shared_ptr<int>> owned;
  (void)owned.get([] { return std::make_shared<int>(42); });
  owned.withValue([] { return std::make_shared<int>(0); },
                  [&](const std::shared_ptr<int>& value) {
                    CHECK(*value == 42);
                    CHECK(value.use_count() == 1);
                  });
}

void a_consumer_can_reenter_the_cache() {
  cursiv::SimpleCache<int> cache;
  (void)cache.get([] { return 5; });
  cache.withValue(
      [] { return 0; },
      [&](const int& value) {
        CHECK(value == 5);
        cache.clear();
        CHECK(cache.get([] { return 7; }) == 7);
        CHECK(value ==
              5);  // released while this consumer still holds its guard
      });
  CHECK(cache.get([] { return 0; }) == 7);
  CHECK(support::throws<std::runtime_error>([&] {
    cache.withValue([] { return 0; },
                    [](const int&) { throw std::runtime_error("consumer"); });
  }));
  CHECK(cache.get([] { return 0; }) == 7);
}

void a_value_consumer_keeps_its_answer_alive_during_clear() {
  cursiv::SimpleCache<std::shared_ptr<int>> cache;
  (void)cache.get([] { return std::make_shared<int>(41); });
  std::weak_ptr<int> previous;
  std::barrier reading(2), resume(2);
  int read = 0;
  std::thread consumer([&] {
    cache.withValue([] { return std::make_shared<int>(0); },
                    [&](const std::shared_ptr<int>& value) {
                      previous = value;
                      reading.arrive_and_wait();
                      resume.arrive_and_wait();
                      read = *value;
                    });
  });
  reading.arrive_and_wait();
  cache.clear();
  support::collect_pending_tables();
  CHECK(!previous.expired());
  CHECK(*cache.get([] { return std::make_shared<int>(42); }) == 42);
  resume.arrive_and_wait();
  consumer.join();
  CHECK(read == 41);
  support::collect_pending_tables();
  CHECK(previous.expired());
}

// A collected value's destructor runs with no cache lock held, so it may
// read or empty the cache, keyed or not.
void a_cleared_value_can_reenter_the_cache_when_destroyed() {
  cursiv::SimpleCache<std::shared_ptr<int>> cache;
  int released = 0, observed = 0;
  (void)cache.get([&] {
    return std::shared_ptr<int>(new int(41), [&](int* value) {
      delete value;
      ++released;
      observed = *cache.get([] { return std::make_shared<int>(7); });
    });
  });
  cache.clear();
  CHECK(released == 1);
  CHECK(observed == 7);

  cursiv::SimpleCache<int, std::shared_ptr<int>> keyed;
  (void)keyed.get(1, [&] {
    return std::shared_ptr<int>(new int(41), [&](int* value) {
      delete value;
      ++released;
      (void)keyed.get(3, [] { return std::make_shared<int>(9); });
      keyed.clear();
      observed = *keyed.get(2, [] { return std::make_shared<int>(8); });
    });
  });
  keyed.clear();
  CHECK(released == 2);
  CHECK(observed == 8);
}

// A clear during a provider leaves the caller its own answer, read with no
// guard: what is released meanwhile can be collected.
void a_stale_answer_holds_back_no_collection() {
  cursiv::SimpleCache<int> cache;
  cursiv::SimpleCache<std::shared_ptr<int>> other;
  std::weak_ptr<int> dropped;
  (void)other.get([&] {
    auto value = std::make_shared<int>(5);
    dropped = value;
    return value;
  });
  bool consumed = false;
  cache.withValue(
      [&] {
        cache.clear();
        return 1;
      },
      [&](const int& value) {
        consumed = value == 1;
        other.clear();
        support::collect_pending_tables();
        CHECK(dropped.expired());
      });
  CHECK(consumed);
}

}  // namespace

int main() {
  a_hit_never_recomputes();
  clearing_an_empty_cache_costs_nothing();
  filling_the_cache_is_linear();
  a_provider_can_fill_another_key();
  a_provider_can_reenter_the_cache();
  a_provider_can_reenter_the_cache(1);
  concurrent_providers_do_not_wait_on_each_other();
  concurrent_providers_do_not_wait_on_each_other(1);
  a_provider_a_clear_overtakes_stores_nothing();
  a_provider_a_clear_overtakes_stores_nothing(1);
  an_evicted_provider_does_not_replace_the_new_generation();
  an_evicted_provider_does_not_replace_the_new_generation(1);
  a_failed_provider_can_be_retried();
  a_failed_provider_can_be_retried(1);
  a_value_cache_keeps_null_and_borrows_without_copying();
  a_consumer_can_reenter_the_cache();
  a_cleared_value_can_reenter_the_cache_when_destroyed();
  a_stale_answer_holds_back_no_collection();
  a_value_consumer_keeps_its_answer_alive_during_clear();
  return cursiv::test::report("SimpleCache_test");
}
