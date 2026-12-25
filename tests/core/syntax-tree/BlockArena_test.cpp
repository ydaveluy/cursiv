#include "cursiv/syntax-tree/BlockArena.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <map>
#include <memory_resource>
#include <new>
#include <set>
#include <utility>

#include "cursiv/Check.hpp"
#include "support/Throws.hpp"

// Wasm linear memory, as an allocator without coalescing sees it: it only
// grows, and a freed range serves again only a request that fits in it. The
// bytes come from the heap; only their place in that memory is modelled.
class LinearMemory final : public std::pmr::memory_resource {
 public:
  std::size_t peak = 0;
  std::size_t last = 0;
  std::size_t blocks() const { return _placed.size(); }

 private:
  void* do_allocate(std::size_t bytes, std::size_t align) override {
    last = bytes;
    // Out of memory well before the address space is.
    if (bytes > std::numeric_limits<std::size_t>::max() / 4)
      throw std::bad_alloc();
    // The smallest freed range that holds it, else new memory at the top.
    auto range = bytes;
    if (const auto fit = _free.lower_bound(bytes); fit != _free.end()) {
      range = *fit;
      _free.erase(fit);
    } else {
      _top += bytes;
      peak = std::max(peak, _top);
    }
    auto* p = std::pmr::new_delete_resource()->allocate(bytes, align);
    _placed.emplace(p, range);
    return p;
  }
  void do_deallocate(void* p, std::size_t bytes, std::size_t align) override {
    const auto range = _placed.find(p);
    _free.insert(range->second);
    _placed.erase(range);
    std::pmr::new_delete_resource()->deallocate(p, bytes, align);
  }
  [[nodiscard]] bool do_is_equal(
      const std::pmr::memory_resource& other) const noexcept override {
    return this == &other;
  }

  std::size_t _top = 0;
  std::multiset<std::size_t> _free;
  // Each live request, and the size of the range it took.
  std::map<void*, std::size_t> _placed;
};

void a_small_tree_shares_one_block() {
  LinearMemory memory;
  cursiv::detail::BlockArena pool(&memory);
  (void)pool.allocate(1024, 8);
  CHECK(memory.last <= 2048);
  const auto peak = memory.peak;
  (void)pool.allocate(3, 1);
  auto* const node = pool.make<std::uint64_t>();
  CHECK(reinterpret_cast<std::uintptr_t>(node) % alignof(std::uint64_t) == 0);
  CHECK(memory.peak == peak);
}

// Models the nodes of a document.
std::size_t parse(cursiv::detail::BlockArena& pool, std::size_t step) {
  constexpr std::size_t kChunk = std::size_t{64} << 10;
  for (std::size_t i = 0; i < 8 * step; ++i) (void)pool.allocate(kChunk, 16);
  return 8 * step * kChunk;
}

void blocks_leave_little_room() {
  for (const std::size_t nodes : {100, 10000, 1000000}) {
    LinearMemory memory;
    cursiv::detail::BlockArena pool(&memory);
    for (std::size_t i = 0; i < nodes; ++i) (void)pool.allocate(64, 8);
    CHECK(memory.peak <= nodes * 64 * 4 / 3);
  }
}

// A document that grows at every reparse needs little more memory than
// its largest parse.
void a_growing_document_reuses_its_blocks() {
  LinearMemory memory;
  std::size_t largest = 0;
  for (std::size_t step = 1; step <= 40; ++step) {
    cursiv::detail::BlockArena pool(&memory);
    largest = std::max(largest, parse(pool, step));
  }
  CHECK(memory.peak <= 2 * largest);
}

// A request whose block header and alignment do not fit beside it in a
// size_t is refused before any block is taken, and a large one is never
// taken from the current block by a pointer sum that wraps around.
void a_request_past_the_address_space_is_refused() {
  LinearMemory memory;
  cursiv::detail::BlockArena pool(&memory);
  const auto refused = [&pool](std::size_t bytes) {
    return support::throws<std::bad_alloc>(
        [&] { (void)pool.allocate(bytes, 16); });
  };
  constexpr auto kMax = std::numeric_limits<std::size_t>::max();
  CHECK(refused(kMax - 16));
  (void)pool.allocate(64, 16);
  CHECK(refused(kMax - 16));
  CHECK(refused(kMax / 2 + 2));
  // ...and the pool still allocates what it can hold.
  CHECK(reinterpret_cast<std::uintptr_t>(pool.allocate(64, 16)) % 16 == 0);
}

// A large allocation takes the room of a shared block, which goes on serving.
void a_large_request_takes_the_room_of_a_block() {
  constexpr auto kHalf = cursiv::detail::BlockArena::kCap / 2;
  LinearMemory memory;
  {
    cursiv::detail::BlockArena pool(&memory);
    while (memory.last < 2 * kHalf) (void)pool.allocate(4096, 8);
    const auto blocks = memory.blocks();
    (void)pool.allocate(kHalf + (std::size_t{64} << 10), 64);
    (void)pool.allocate(8, 8);
    CHECK(memory.blocks() == blocks);
    // One that does not fit gets its own, and the shared block serves on.
    (void)pool.allocate(kHalf, 8);
    (void)pool.allocate(8, 8);
    CHECK(memory.blocks() == blocks + 1);
  }
  CHECK(memory.blocks() == 0);
}

int main() {
  cursiv::test::countExpectations();
  a_small_tree_shares_one_block();
  a_growing_document_reuses_its_blocks();
  a_request_past_the_address_space_is_refused();
  blocks_leave_little_room();
  a_large_request_takes_the_room_of_a_block();
  return cursiv::test::report("BlockArena_test");
}
