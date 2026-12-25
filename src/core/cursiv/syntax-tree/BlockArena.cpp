#include "cursiv/syntax-tree/BlockArena.hpp"

#include <algorithm>
#include <limits>
#include <new>
#include <span>
#include <string>
#include <string_view>

namespace cursiv::detail {

void* BlockArena::grow(std::size_t bytes, std::size_t align) {
  align = std::max(align, kAlignment);
  // The cursor moves by whole units, so a shared block ends on one.
  const auto overhead = sizeof(Block) + align + kAlignment;
  if (bytes > std::numeric_limits<std::size_t>::max() - overhead)
    throw std::bad_alloc();

  std::size_t size = bytes + overhead;
  const bool own = size > kCap / 2;
  if (!own) size = std::max({size, _next, kLeast}) & ~(kAlignment - 1);
  auto* const block = static_cast<Block*>(_upstream->allocate(size, align));
  *block = Block{_blocks, size, align};
  _blocks = block;

  // A quarter more at each block leaves little room at the end.
  _held += size;
  _next = std::min(_held / 4, kCap);
  char* const at = block->data();
  if (!own) {
    _at = at + roundUp(bytes, kAlignment);
    _end = reinterpret_cast<char*>(block) + size;
  }
  return at;
}

BlockArena::~BlockArena() {
  while (_blocks != nullptr) {
    Block* const prev = _blocks->prev;
    _upstream->deallocate(_blocks, _blocks->size, _blocks->align);
    _blocks = prev;
  }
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
