#include "cursiv/syntax-tree/BlockArena.hpp"

#include <algorithm>
#include <bit>
#include <limits>
#include <new>
#include <span>
#include <string>
#include <string_view>

namespace cursiv::detail {

namespace {

constexpr std::size_t kLargestPower =
    std::size_t{1} << (std::numeric_limits<std::size_t>::digits - 1);

}  // namespace

void* BlockArena::grow(std::size_t bytes, std::size_t align) {
  const auto overhead = sizeof(Block) + align;
  if (bytes > std::numeric_limits<std::size_t>::max() - overhead)
    throw std::bad_alloc();

  const auto room = bytes + overhead;
  const bool dedicated = room > kCap / 2;
  std::size_t size;
  if (dedicated) {
    // Round the payload separately so a power of two only pays for the header.
    size = std::max(bytes, align) >= kLargestPower
               ? room
               : std::bit_ceil(bytes) + overhead;
  } else {
    size = std::max(std::bit_floor(_next), std::bit_ceil(room));
  }
  const auto blockAlign = std::max(align, alignof(Block));
  auto* const block =
      static_cast<Block*>(_upstream->allocate(size, blockAlign));
  *block = Block{_blocks, size, blockAlign, dedicated};
  _blocks = block;

  // Target half the storage requested so far for the next shared block.
  _next = std::min(_next + size / 2, kCap);
  char* const at = block->data();
  if (!dedicated) {
    _at = at + roundUp(bytes, kAlignment);
    _end = reinterpret_cast<char*>(block) + size;
  }
  return at;
}

void BlockArena::do_deallocate(void* p, std::size_t bytes,
                               std::size_t align) noexcept {
  if (sizeof(Block) + align + bytes <= kCap / 2) return;
  for (Block** at = &_blocks; *at != nullptr; at = &(*at)->prev) {
    if ((*at)->dedicated && (*at)->data() == p) {
      Block* const gone = *at;
      *at = gone->prev;
      _upstream->deallocate(gone, gone->size, gone->align);
      return;
    }
  }
}

void BlockArena::release() noexcept {
  while (_blocks != nullptr) {
    Block* const prev = _blocks->prev;
    _upstream->deallocate(_blocks, _blocks->size, _blocks->align);
    _blocks = prev;
  }
  _at = _end = nullptr;
  _next = 0;
}

std::string_view keepJoined(BlockArena& arena,
                            std::span<const std::string_view> parts,
                            JoinedText* last) {
  std::size_t size = 0, prefix = 0;
  auto middle = parts.size();
  for (std::size_t i = 0; i < parts.size(); ++i) {
    const auto part = parts[i];
    if (part.size() > std::numeric_limits<std::size_t>::max() - size)
      throw std::bad_alloc();
    if (last && !part.empty() && part.data() == last->text.data() &&
        part.size() == last->text.size()) {
      middle = i;
      prefix = size;
    }
    size += part.size();
  }
  const auto copy = [](char* dest, std::span<const std::string_view> from) {
    for (const auto part : from) {
      if (!part.empty())
        std::char_traits<char>::copy(dest, part.data(), part.size());
      dest += part.size();
    }
  };
  std::size_t spare = 0;
  if (last != nullptr && middle < parts.size()) {
    const auto suffix = size - prefix - last->text.size();
    const auto storage = last->storage;
    const auto left =
        static_cast<std::size_t>(last->text.data() - storage.data());
    if (prefix <= left && suffix <= storage.size() - left - last->text.size()) {
      char* const begin = storage.data() + left - prefix;
      copy(begin, parts.first(middle));
      copy(begin + prefix + last->text.size(), parts.subspan(middle + 1));
      return last->text = {begin, size};
    }
    if (size <= std::numeric_limits<std::size_t>::max() / 2) spare = size;
  }
  const auto capacity = std::max<std::size_t>(1, size + spare);
  char* const storage =
      static_cast<char*>(arena.allocate(capacity, alignof(char)));
  char* const begin = storage + spare / 2;
  copy(begin, parts);
  const std::string_view text(begin, size);
  if (last) *last = {{storage, capacity}, text};
  return text;
}

}  // namespace cursiv::detail
