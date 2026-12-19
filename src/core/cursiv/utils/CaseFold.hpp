#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <string_view>

#include "cursiv/text/scalar_at.hpp"
#include "cursiv/text/unicode/UnicodeFold.hpp"
#include "cursiv/utils/macros.hpp"

// Case folding for case-insensitive keywords and names: Unicode simple
// folding between cases of the same UTF-8 length. The scope walk and the index
// key must fold with these same functions.

namespace cursiv {

namespace detail {

// The scalar `cp` folds to: its lower case, mostly.
[[nodiscard]] constexpr char32_t fold_scalar(char32_t cp) noexcept {
  if (cp >= unicode::detail::kFoldEnd) return cp;
  const std::uint8_t block = unicode::detail::kFoldPage[cp >> 6u];
  return static_cast<char32_t>(
      static_cast<std::int32_t>(cp) +
      unicode::detail::kFoldDelta[unicode::detail::kFoldBlock[block]
                                                             [cp & 63u]]);
}

// The fold deltas negated, ascending: a scalar that folds to `to` is `to`
// plus one of them.
inline constexpr auto kUnfoldOffsets = [] {
  std::array<std::int32_t, std::size(unicode::detail::kFoldDelta)> out{};
  for (std::size_t i = 0; i < out.size(); ++i)
    out[i] = -unicode::detail::kFoldDelta[i];
  std::ranges::sort(out);
  return out;
}();

// Calls `each` with every other scalar that folds as `cp` does, its other
// cases: the one it folds to first, then the others ascending.
template <class Each>
constexpr void for_each_other_case(char32_t cp, Each&& each) {
  if (cp < 0x80) {  // an ASCII letter has its other ASCII case alone
    if (cp - U'a' < 26u) each(cp - 32);
    if (cp - U'A' < 26u) each(cp + 32);
    return;
  }
  const char32_t to = fold_scalar(cp);
  if (to != cp) each(to);
  for (const std::int32_t offset : kUnfoldOffsets) {
    const auto x =
        static_cast<char32_t>(static_cast<std::int32_t>(to) + offset);
    if (offset != 0 && x != cp && fold_scalar(x) == to) each(x);
  }
}

// Whether `cp` has another case.
[[nodiscard]] constexpr bool has_other_case(char32_t cp) {
  bool found = false;
  if (fold_scalar(cp) != cp) return true;
  for_each_other_case(cp, [&found](char32_t) { found = true; });
  return found;
}

// Whether `text` holds a letter with another case, which folding changes.
[[nodiscard]] constexpr bool has_cased_letter(std::string_view text) {
  for (std::size_t i = 0; i < text.size();) {
    std::size_t len = 0;
    if (const char32_t cp = scalarAt(text.data() + i, text.size() - i, len);
        len != 0 && has_other_case(cp))
      return true;
    i += len != 0 ? len : 1;
  }
  return false;
}

// For ASCII, adding 63 reaches bit 7 at 'A', adding 37 after 'Z'.
[[nodiscard]] inline std::uint64_t fold_word(std::uint64_t w) noexcept {
  const auto upper = (w + 0x3f3f3f3f3f3f3f3full) ^ (w + 0x2525252525252525ull);
  return w | ((upper & 0x8080808080808080ull) >> 2u);
}

template <class Word>
[[nodiscard]] inline std::uint64_t load(const char* p) noexcept {
  Word w = 0;
  std::memcpy(&w, p, sizeof w);  // constant size: one load, no call
  return w;
}

// Overlap the previous word for a partial tail. Short names repeat their
// final byte when needed to fill the first three bytes.
[[nodiscard]] inline std::uint64_t last_word(std::string_view name) noexcept {
  const char* p = name.data();
  const auto n = name.size();
  if (n >= 8) return load<std::uint64_t>(p + n - 8);
  if (n >= 4)
    return load<std::uint32_t>(p) | (load<std::uint32_t>(p + n - 4) << 32u);
  if (n >= 2)
    return load<std::uint16_t>(p) | (load<std::uint8_t>(p + n - 1) << 16u);
  return n ? load<std::uint8_t>(p) * 0x10101u : 0;
}

inline constexpr std::uint64_t kHashMix = 0x9e3779b97f4a7c15ull;

// Full avalanche, not a fold: the table indexes with the low bits and tags
// with the high ones, so a short name's entropy must reach all the way up.
[[nodiscard]] inline std::uint64_t hash_avalanche(std::uint64_t h) noexcept {
  h ^= h >> 33u;
  h *= 0xff51afd7ed558ccdull;
  h ^= h >> 33u;
  h *= 0xc4ceb9fe1a85ec53ull;
  return h ^ (h >> 33u);
}

// The scalar at `p`, folded, and in `len` the bytes it takes. A byte that
// starts no scalar reads alone, as a value past every scalar.
[[nodiscard]] inline char32_t folded_at(const char* p, std::size_t avail,
                                        std::size_t& len) noexcept {
  const char32_t lead = static_cast<unsigned char>(*p);
  if (lead < 0x80u) {
    len = 1;
    return lead - U'A' < 26u ? lead + 32u : lead;
  }
  // Two bytes, as Latin, Greek and Cyrillic letters are, decoded in place.
  if (lead >= 0xC2u && lead < 0xE0u && avail >= 2 &&
      (static_cast<unsigned char>(p[1]) & 0xC0u) == 0x80u) {
    len = 2;
    return fold_scalar(((lead & 0x1Fu) << 6u) |
                       (static_cast<unsigned char>(p[1]) & 0x3Fu));
  }
  const char32_t cp = scalarAt(p, avail, len);
  if (len != 0) return fold_scalar(cp);
  len = 1;
  return 0x110000u + static_cast<unsigned char>(*p);
}

// A name holding a non-ASCII byte, which no ASCII name equals: multiply-xor
// over its folded scalars. Out of line, as is the compare below: inlined,
// they cost the ASCII path its registers.
[[nodiscard]] CURSIV_NOINLINE inline std::uint64_t folded_scalars_hash(
    const char* name, std::size_t size) noexcept {
  std::uint64_t h = 0x84222325cbf29ce4ull;
  for (std::size_t i = 0, len = 0; i < size; i += len)
    h = (h ^ folded_at(name + i, size - i, len)) * kHashMix;
  return hash_avalanche(h);
}

// Two names of `size` bytes, scalar by scalar, each folded: a letter and its
// other cases take as many bytes, so equal names stay in step.
[[nodiscard]] CURSIV_NOINLINE inline bool folded_scalars_equal(
    const char* a, const char* b, std::size_t size) noexcept {
  for (std::size_t i = 0, la = 0, lb = 0; i < size; i += la)
    if (folded_at(a + i, size - i, la) != folded_at(b + i, size - i, lb))
      return false;
  return true;
}

}  // namespace detail

// Multiply-xor over the folded words -- one pass, no temporary string. The
// length seeds the hash, so a short name and its zero-padded tail differ. A
// name with a non-ASCII byte hashes its folded scalars instead.
[[nodiscard]] inline std::uint64_t foldedHash(std::string_view name) noexcept {
  using detail::kHashMix;
  std::uint64_t h = 0xcbf29ce484222325ull ^ (name.size() * kHashMix);
  const auto last = detail::last_word(name);
  std::uint64_t bytes = last;
  for (std::size_t i = 0; name.size() - i > 8; i += 8) {
    const auto w = detail::load<std::uint64_t>(name.data() + i);
    bytes |= w;
    h = (h ^ detail::fold_word(w)) * kHashMix;
  }
  if (!name.empty()) h = (h ^ detail::fold_word(last)) * kHashMix;
  if ((bytes & 0x8080808080808080ull) != 0) [[unlikely]]
    return detail::folded_scalars_hash(name.data(), name.size());
  return detail::hash_avalanche(h);
}

namespace detail {

// The size of an open-addressed table keyed by `foldedHash`: the smallest
// power of two that leaves it at most half full, so a linear probe stays short.
[[nodiscard]] inline std::size_t table_size(std::size_t entries) noexcept {
  return std::bit_ceil(std::max<std::size_t>(entries * 2, 1));
}

// How two names compare: `Folded` when only case tells them apart.
enum class NameMatch : unsigned { None, Folded, Exact };

// Compare the tail first: it covers short names and leaves only full words.
[[nodiscard]] CURSIV_ALWAYS_INLINE inline NameMatch name_match(
    std::string_view a, std::string_view b,
    bool caseSensitive = false) noexcept {
  using enum NameMatch;
  if (a.size() != b.size()) return None;
  auto match = Exact;
  auto x = last_word(a);
  auto y = last_word(b);
  const char* pa = a.data();
  const char* pb = b.data();
  for (auto n = a.size();; n -= 8, pa += 8, pb += 8) {
    if (x != y) {
      if (caseSensitive) return None;
      if ((x | y) & 0x8080808080808080ull)
        return folded_scalars_equal(a.data(), b.data(), a.size()) ? Folded
                                                                  : None;
      if (fold_word(x) != fold_word(y)) return None;
      match = Folded;
    }
    if (n <= 8) return match;
    x = load<std::uint64_t>(pa);
    y = load<std::uint64_t>(pb);
  }
}

}  // namespace detail

// Whether two names are the same up to case.
[[nodiscard]] inline bool foldedEqual(std::string_view a,
                                      std::string_view b) noexcept {
  return detail::name_match(a, b) != detail::NameMatch::None;
}

}  // namespace cursiv
