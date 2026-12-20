// The memory a tree and its AST are allocated from, freed all at once.
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <memory_resource>
#include <span>
#include <string_view>

namespace cursiv::detail {

// Blocks grow with demand up to the cap. A request over half the cap that
// cannot fit gets its own block, returned on deallocation.
class BlockArena final : public std::pmr::memory_resource {
 public:
  explicit BlockArena(
      std::pmr::memory_resource* upstream = std::pmr::new_delete_resource())
      : _upstream(upstream) {}
  BlockArena(const BlockArena&) = delete;
  BlockArena& operator=(const BlockArena&) = delete;
  ~BlockArena() override { release(); }

  // The caller destroys the object before releasing its storage.
  template <class T>
  T* make() {
    void* const storage = do_allocate(sizeof(T), alignof(T));
    return std::construct_at(static_cast<T*>(storage));
  }

  // Every block back to the upstream resource.
  void release() noexcept;

  static constexpr std::size_t kCap = std::size_t{4} << 20;

 private:
  // The cursor stays aligned for consecutive AST nodes, even after text.
  static constexpr std::size_t kAlignment = 8;
  static constexpr std::size_t roundUp(std::size_t bytes, std::size_t align) {
    return (bytes + align - 1) & ~(align - 1);
  }

  struct alignas(kAlignment) Block {
    Block* prev;
    std::size_t size;
    std::size_t align;
    bool dedicated;

    char* data() noexcept {
      return reinterpret_cast<char*>(this) + roundUp(sizeof(Block), align);
    }
  };

  void* do_allocate(std::size_t bytes, std::size_t align) override {
    if (bytes == 0) bytes = 1;
    const auto address = reinterpret_cast<std::uintptr_t>(_at);
    const auto pad =
        align <= kAlignment ? 0 : roundUp(address, align) - address;
    const auto left = static_cast<std::size_t>(_end - _at);
    if (pad > left || bytes > left - pad) [[unlikely]]
      return grow(bytes, align);
    char* const at = _at + pad;
    _at = at + roundUp(bytes, kAlignment);
    return at;
  }
  void* grow(std::size_t bytes, std::size_t align);
  void do_deallocate(void* p, std::size_t bytes,
                     std::size_t align) noexcept override;
  [[nodiscard]] bool do_is_equal(
      const std::pmr::memory_resource& other) const noexcept override {
    return this == &other;
  }

  std::size_t _next = 0;
  std::pmr::memory_resource* _upstream;
  Block* _blocks = nullptr;
  char* _at = nullptr;
  char* _end = nullptr;
};

// A text kept in an arena, and the storage around it a later join may use.
struct JoinedText {
  std::span<char> storage;
  std::string_view text;
};

// `parts` joined, as text that lives as long as `arena`. When `last` is one of
// the parts, the join grows it in place if there is room; `last` then holds
// the result.
[[nodiscard]] std::string_view keepJoined(
    BlockArena& arena, std::span<const std::string_view> parts,
    JoinedText* last = nullptr);

}  // namespace cursiv::detail
