#include "cursiv/utils/ConcurrentTable.hpp"

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <type_traits>
#include <vector>

#include "cursiv/Check.hpp"
#include "cursiv/utils/SimpleCache.hpp"
#include "support/PendingTables.hpp"

namespace {

using support::while_another_thread_reads;

}  // namespace

// Every member is compiled, in both storages.
template class cursiv::detail::ConcurrentTable<int, int>;
template class cursiv::detail::ConcurrentTable<std::string, int>;
template class cursiv::detail::ConcurrentTable<int, std::string>;

namespace {

// Several threads insert the same keys in different orders while the table
// grows: no key is lost or stored twice, and each keeps its first value.
template <class V, class Make>
void a_table_keeps_every_key_through_growth(Make make) {
  constexpr int kThreads = 8;
  constexpr int kKeys = 20000;
  cursiv::detail::ConcurrentTable<int, V> table;
  std::atomic<int> wrong{0};
  std::vector<std::thread> threads;
  for (int t = 0; t < kThreads; ++t)
    threads.emplace_back([&, t] {
      for (int k = 0; k < kKeys; ++k) {
        const int key = (k * 7919 + t * 104729) % kKeys;
        V value = make(key);
        const std::optional<V> kept =
            table.insert(table.generation(), key, value);
        if (!kept || !(*kept == make(key))) ++wrong;
      }
    });
  for (auto& thread : threads) thread.join();
  CHECK(wrong.load() == 0);
  std::size_t stored = 0;
  table.forEach([&](const auto&, const V&) { ++stored; });
  CHECK(stored == kKeys);
  int found = 0;
  for (int k = 0; k < kKeys; ++k)
    if (const std::optional<V> v = table.find(k); v && *v == make(k)) ++found;
  CHECK(found == kKeys);
}

// Copying a value into its slot picks the copy constructor, never one that
// takes a non-const reference and may throw: a reserved slot is always
// published, so a second insert of the key does not wait forever.
struct alignas(16) PickyValue {
  int payload = 0;
  PickyValue() = default;
  explicit PickyValue(int p) : payload(p) {}
  PickyValue(const PickyValue&) = default;
  PickyValue(PickyValue&&) = default;
  PickyValue& operator=(const PickyValue&) = default;
  PickyValue& operator=(PickyValue&&) = default;
  template <class T>
    requires std::is_same_v<T, PickyValue>
  PickyValue(T&) {
    throw std::runtime_error("picked");
  }
};

void a_slot_is_filled_by_the_copy_constructor() {
  cursiv::detail::ConcurrentTable<int, PickyValue> table;
  PickyValue first(1);
  PickyValue second(2);
  CHECK(table.insert(table.generation(), 7, first)->payload == 1);
  CHECK(table.insert(table.generation(), 7, second)->payload == 1);
  table.forEach([](const auto&, const PickyValue& value) {
    CHECK(reinterpret_cast<std::uintptr_t>(&value) % alignof(PickyValue) == 0);
  });
}

// Nor one that takes the value as a temporary: the slot's members are built
// from the arguments themselves, not moved in from a pair built first.
struct MovedValue {
  int payload = 0;
  explicit MovedValue(int p) : payload(p) {}
  MovedValue(const MovedValue&) = default;
  MovedValue& operator=(const MovedValue&) = default;
  template <class U>
    requires std::is_same_v<std::remove_cvref_t<U>, MovedValue>
  MovedValue(U&&) {
    throw std::runtime_error("moved");
  }
};

void a_slot_is_not_filled_from_a_temporary() {
  cursiv::detail::ConcurrentTable<int, MovedValue> table;
  MovedValue first(1);
  MovedValue second(2);
  CHECK(table.insert(table.generation(), 7, first)->payload == 1);
  CHECK(table.insert(table.generation(), 7, second)->payload == 1);
}

// Keys of one hash fill one run of groups, and doubling would not part
// them: the table probes on instead of growing without end.
struct OneHash {
  std::size_t operator()(int) const noexcept { return 42; }
};

void keys_of_one_hash_still_fit() {
  cursiv::detail::ConcurrentTable<int, int, OneHash> table;
  constexpr int kKeys = 2000;
  for (int k = 0; k < kKeys; ++k) {
    int value = k * 2;
    CHECK(*table.insert(table.generation(), k, value) == k * 2);
  }
  int found = 0;
  for (int k = 0; k < kKeys; ++k)
    if (const std::optional<int> v = table.find(k); v && *v == k * 2) ++found;
  CHECK(found == kKeys);
}

// Counts the values alive, so a test sees when a table's are freed.
struct Live {
  static inline int count = 0;
  Live() { ++count; }
  Live(const Live&) { ++count; }
  Live& operator=(const Live&) = default;
  ~Live() { --count; }
};

// A slot's tag spares a lookup the keys it cannot hold: about one key
// compared per hit and almost none per miss, on a 32-bit target as well,
// where the hash a standard `std::hash` gives is half as wide.
struct CountingEqual {
  static inline std::size_t compared = 0;
  bool operator()(std::uintptr_t a, std::uintptr_t b) const noexcept {
    ++compared;
    return a == b;
  }
};

void a_lookup_compares_about_one_key() {
  constexpr std::size_t kKeys = 4096;
  const auto key = [](std::size_t k) -> std::uintptr_t {
    return 0x10000 + 48 * k;
  };
  cursiv::detail::ConcurrentTable<std::uintptr_t, int,
                                  std::hash<std::uintptr_t>, CountingEqual>
      table;
  for (std::size_t k = 0; k < kKeys; ++k) {
    int value = static_cast<int>(k);
    CHECK(table.insert(table.generation(), key(k), value).has_value());
  }
  CountingEqual::compared = 0;
  for (std::size_t k = 0; k < kKeys; ++k) CHECK(table.find(key(k)).has_value());
  CHECK(CountingEqual::compared < kKeys * 11 / 10);
  CountingEqual::compared = 0;
  for (std::size_t k = 0; k < kKeys; ++k)
    CHECK(!table.find(key(k) + 8).has_value());
  CHECK(CountingEqual::compared < kKeys / 10);
}

// A reader that stays holds back only what was released after it came: what
// was released before is freed meanwhile, and the rest once it leaves. A
// `forEach` still running is such a reader.
void a_guard_holds_back_only_what_follows_it() {
  support::collect_pending_tables();
  cursiv::detail::ConcurrentTable<int, Live> before;
  cursiv::detail::ConcurrentTable<int, Live> after;
  const auto fill = [](cursiv::detail::ConcurrentTable<int, Live>& table) {
    Live value;
    CHECK(table.insert(table.generation(), 1, value).has_value());
  };
  fill(before);
  fill(after);
  CHECK(Live::count == 2);
  cursiv::detail::ConcurrentTable<int, int> reader;
  int one = 1;
  CHECK(reader.insert(reader.generation(), 1, one).has_value());
  // Still pending as the reader below comes: another read held it.
  while_another_thread_reads(reader, [&] { before.clear(); });
  CHECK(Live::count == 2);
  reader.forEach([&](const auto&, int) {
    after.clear();
    support::collect_pending_tables();
    CHECK(Live::count == 1);
  });
  CHECK(Live::count == 0);
}

// A release needs no later one: each clear frees what it drops, one right
// after another; one made during a read goes as the read leaves, and one
// another thread's read held goes with the cache.
void a_pending_free_needs_no_later_one() {
  std::weak_ptr<int> first;
  std::weak_ptr<int> second;
  const auto value = [](std::weak_ptr<int>& life) {
    return [&life] {
      auto made = std::make_shared<int>(1);
      life = made;
      return made;
    };
  };
  cursiv::SimpleCache<std::shared_ptr<int>> single;
  cursiv::SimpleCache<int, std::shared_ptr<int>> keyed;
  (void)single.get(value(first));
  (void)keyed.get(1, value(second));
  single.clear();
  keyed.clear();
  CHECK(first.expired());
  CHECK(second.expired());

  cursiv::detail::ConcurrentTable<int, int> reader;
  int one = 1;
  CHECK(reader.insert(reader.generation(), 1, one).has_value());
  (void)keyed.get(2, value(second));
  reader.forEach([&](const auto&, int) {
    keyed.clear();
    CHECK(!second.expired());
  });
  CHECK(second.expired());

  {
    cursiv::SimpleCache<int, std::shared_ptr<int>> held;
    (void)held.get(1, value(first));
    while_another_thread_reads(reader, [&] { held.clear(); });
    CHECK(!first.expired());
  }
  CHECK(first.expired());
}

// Lookups race with inserts of other keys, growths and clears: each finds its
// own key's value or none. A new table each round, as a small one races most.
void a_lookup_during_inserts_finds_its_own_value() {
  std::atomic<int> wrong{0};
  for (unsigned round = 0; round < 20; ++round) {
    cursiv::detail::ConcurrentTable<std::string, std::shared_ptr<int>> table;
    std::atomic<bool> done{false};
    std::vector<std::thread> threads;
    for (unsigned t = 0; t < 6; ++t)
      threads.emplace_back([&, t] {
        for (unsigned i = 0; i < 6000; ++i) {
          const int k = static_cast<int>((i * 7919 + t * 104729) % 1500);
          const auto value = table.findOrCompute(
              "a key too long to be stored inline " + std::to_string(k),
              [&] { return std::make_shared<int>(k); });
          if (*value != k) ++wrong;
        }
      });
    std::thread clearer([&] {
      while (!done.load(std::memory_order_relaxed)) {
        table.clear();
        std::this_thread::sleep_for(std::chrono::microseconds(20));
      }
    });
    for (auto& thread : threads) thread.join();
    done = true;
    clearer.join();
  }
  CHECK(wrong.load() == 0);
  support::collect_pending_tables();
}

// A clear that comes while a growth is under way takes out the table the
// growth started from, and the successor it never published goes with it.
// The sanitizers' leak check reads this one.
void a_clear_during_a_growth_frees_its_successor() {
  cursiv::detail::ConcurrentTable<int, int> table;
  std::atomic<bool> done{false};
  std::thread clearer([&] {
    while (!done.load(std::memory_order_relaxed)) table.clear();
  });
  for (int round = 0; round < 2000; ++round)
    for (int k = 0; k < 64; ++k) {
      int value = k;
      (void)table.insert(table.generation(), k, value);
    }
  done = true;
  clearer.join();
  support::collect_pending_tables();
}

// A thread leaves the readers as it ends, even when a thread-local object
// destroyed after that still reads through a guard: a collection would
// otherwise read the epoch of a thread that is gone.
struct ReadsAtExit {
  cursiv::detail::ConcurrentTable<int, int>* table = nullptr;
  ~ReadsAtExit() {
    if (table != nullptr) (void)table->find(1);
  }
};

void a_thread_leaves_the_readers_even_from_a_late_guard() {
  cursiv::detail::ConcurrentTable<int, int> table;
  int value = 1;
  (void)table.insert(table.generation(), 1, value);
  for (int i = 0; i < 2000; ++i)
    std::thread([&] {
      static thread_local ReadsAtExit late;
      late.table = &table;
      CHECK(table.find(1).has_value());
    }).join();
  table.clear();
  support::collect_pending_tables();
}

}  // namespace

int main() {
  a_table_keeps_every_key_through_growth<int>([](int k) { return k * 3; });
  a_table_keeps_every_key_through_growth<std::string>(
      [](int k) { return std::to_string(k); });
  a_thread_leaves_the_readers_even_from_a_late_guard();
  a_clear_during_a_growth_frees_its_successor();
  a_lookup_during_inserts_finds_its_own_value();
  a_slot_is_filled_by_the_copy_constructor();
  a_slot_is_not_filled_from_a_temporary();
  keys_of_one_hash_still_fit();
  a_lookup_compares_about_one_key();
  a_guard_holds_back_only_what_follows_it();
  a_pending_free_needs_no_later_one();
  return cursiv::test::report("ConcurrentTable_test");
}
