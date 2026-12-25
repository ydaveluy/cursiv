#include "cursiv/references/ImportedNames.hpp"

#include <algorithm>
#include <atomic>
#include <barrier>
#include <cstddef>
#include <cstdint>
#include <numeric>
#include <stop_token>
#include <thread>
#include <utility>
#include <vector>

#include "cursiv/Check.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "support/Throws.hpp"

namespace {

std::vector<std::uint64_t> sorted_names(
    const cursiv::ImportedNames& names,
    const cursiv::CancellationToken& token = cursiv::kNoCancel) {
  auto found = names.snapshot(token);
  std::ranges::sort(found);
  return found;
}

void zero_and_colliding_hashes_are_kept() {
  cursiv::ImportedNames names;
  CHECK(names.snapshot(cursiv::kNoCancel).empty());
  names.record(0, 0, 1);
  names.record(0, 0, 1);
  CHECK(names.snapshot(cursiv::kNoCancel) == std::vector<std::uint64_t>{0});
  for (const std::uint64_t hash : {1, 9, 17, 1, 9, 0, 17, 1})
    names.record(hash, 0, 1);
  const std::vector<std::uint64_t> expected{0, 1, 9, 17};
  std::stop_source stop;
  CHECK(sorted_names(names, stop.get_token()) == expected);
  stop.request_stop();
  CHECK(support::throws<cursiv::OperationCancelled>(
      [&] { (void)names.snapshot(stop.get_token()); }));
  CHECK(sorted_names(names) == expected);
  names.record(9, 0, 1);
  names.record(1, 0, 1);
  CHECK(sorted_names(names) == expected);
}

void clear_forgets_every_hash() {
  cursiv::ImportedNames names;
  for (std::uint64_t hash = 0; hash < 32; ++hash) names.record(hash, 0, 1);
  CHECK(names.snapshot(cursiv::kNoCancel).size() == 32);
  names.clear();
  CHECK(names.snapshot(cursiv::kNoCancel).empty());
  for (std::uint64_t hash = 24; hash < 32; ++hash) names.record(hash, 0, 1);
  names.record(0, 0, 1);
  CHECK(sorted_names(names) ==
        std::vector<std::uint64_t>{0, 24, 25, 26, 27, 28, 29, 30, 31});
  names.clear();
  names.record(0, 0, 1);
  names.record(31, 0, 1);
  CHECK(sorted_names(names) == std::vector<std::uint64_t>{0, 31});
}

void concurrent_recording_and_snapshots_keep_every_name() {
  cursiv::ImportedNames names;
  std::barrier start(5);
  std::atomic<unsigned> finished{0};
  std::vector<std::jthread> writers;
  for (unsigned writer = 0; writer < 4; ++writer)
    writers.emplace_back([&, writer] {
      start.arrive_and_wait();
      for (unsigned round = 0; round < 16; ++round)
        for (std::uint64_t hash = 0; hash < 128; ++hash) {
          const auto value = (hash + writer * 17) % 128;
          names.record(value, 0, 1);
          names.record(value, 0, 1);
        }
      ++finished;
    });
  start.arrive_and_wait();
  std::vector<std::uint64_t> previous;
  do {
    auto current = sorted_names(names);
    CHECK(std::ranges::adjacent_find(current) == current.end());
    CHECK(std::ranges::includes(current, previous));
    CHECK(current.empty() || current.back() < 128);
    previous = std::move(current);
  } while (finished.load() != 4);
  writers.clear();
  std::vector<std::uint64_t> expected(128);
  std::iota(expected.begin(), expected.end(), std::uint64_t{0});
  CHECK(sorted_names(names) == expected);
}

// Workers fill neighbouring places at once, each reference with up to three
// names, some of them past the last place.
void names_of_neighbouring_references_are_all_kept() {
  constexpr std::size_t kSites = 5000;
  cursiv::ImportedNames names;
  std::barrier start(4);
  std::vector<std::jthread> writers;
  for (std::size_t writer = 0; writer < 4; ++writer)
    writers.emplace_back([&, writer] {
      start.arrive_and_wait();
      for (auto rank = writer; rank < kSites + 4; rank += 4)
        for (std::uint64_t name = 0; name <= rank % 3; ++name)
          names.record(rank * 4 + name + 1, rank, kSites);
    });
  writers.clear();
  std::vector<std::uint64_t> expected;
  for (std::size_t rank = 0; rank < kSites + 4; ++rank)
    for (std::uint64_t name = 0; name <= rank % 3; ++name)
      expected.push_back(rank * 4 + name + 1);
  CHECK(sorted_names(names) == expected);
}

}  // namespace

int main() {
  zero_and_colliding_hashes_are_kept();
  clear_forgets_every_hash();
  concurrent_recording_and_snapshots_keep_every_name();
  names_of_neighbouring_references_are_all_kept();
  return cursiv::test::report("ImportedNames_test");
}
