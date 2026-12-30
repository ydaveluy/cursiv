#include "cursiv/engine/recovery/Typos.hpp"

#include <algorithm>
#include <bit>
#include <cstddef>
#include <utility>

#include "cursiv/engine/parser/Language.hpp"
#include "cursiv/utils/edit_distance.hpp"

namespace cursiv::engine {

namespace {

constexpr std::size_t kFaults = 3;
// The letters each fault needs read right, and those each past the first takes.
constexpr std::size_t kFaultValid = 2;
constexpr std::size_t kFaultLetters = 5;

// The letters of a word in lower case, one past ASCII as all its bytes.
std::u32string lowered(std::string_view word) {
  std::u32string text;
  for (const char c : word) {
    const char32_t byte = static_cast<unsigned char>(c);
    if ((byte & 0xC0) == 0x80 && !text.empty())
      text.back() = text.back() << 8 | byte;
    else
      text += byte >= 'A' && byte <= 'Z' ? byte + 32 : byte;
  }
  return text;
}

std::uint32_t letters_of(std::u32string_view word) {
  std::uint32_t letters = 0;
  for (const char32_t c : word) letters |= 1u << (c & 31);
  return letters;
}

}  // namespace

// One fault up to 5 letters, two from 6, three from 10. A letter one alone
// holds is a fault at least.
std::uint32_t Keywords::Keyword::cost(std::u32string_view word,
                                      std::uint32_t held) const {
  if (std::popcount(held & ~letters) > static_cast<int>(kFaults) ||
      std::popcount(letters & ~held) > static_cast<int>(kFaults))
    return kReplaceCost;
  const auto faults = detail::edit_distance<char32_t>(word, text, kFaults);
  const auto length = std::max(word.size(), text.size());
  const auto extra = (std::max<std::size_t>(faults, 1) - 1) * kFaultLetters;
  if (faults > kFaults || extra >= length + 1 ||
      length < faults * (kFaultValid + 1))
    return kReplaceCost;
  return static_cast<std::uint32_t>(kRereadCost + (kReplaceCost - kRereadCost) *
                                                      extra / (length + 1));
}

Keywords::Keywords(const Language& language) {
  const Tables& t = language.tables;
  for (std::uint16_t term = 1; term < t.terminalCount; ++term) {
    if ((t.terminalRank[term] & 1) != 0) continue;
    for (const std::string_view word :
         language.grammar.terminals[term].spellings) {
      auto text = lowered(word);
      const auto letters = letters_of(text);
      _all.push_back({std::move(text), word, letters, term});
    }
  }
}

std::vector<Typo> Keywords::near(std::string_view word,
                                 const std::uint64_t* set) const {
  std::vector<Typo> found;
  if (word.size() < kFaultValid) return found;
  const std::u32string text = lowered(word);
  const std::uint32_t letters = letters_of(text);
  for (const Keyword& k : _all) {
    // Spelled right, the lexer refused it there.
    if (k.spelling == word ||
        (set[k.terminal / 64] >> (k.terminal % 64) & 1) == 0)
      continue;
    const auto cost = k.cost(text, letters);
    if (cost < kReplaceCost)
      found.push_back(
          {static_cast<std::uint32_t>(word.size()), k.terminal, cost});
  }
  std::ranges::stable_sort(found, {}, &Typo::cost);
  return found;
}

bool Keywords::misspelt(std::string_view word) const {
  if (word.size() < kFaultValid) return false;
  const std::u32string text = lowered(word);
  const std::uint32_t letters = letters_of(text);
  bool found = false;
  for (const Keyword& k : _all) {
    if (k.text == text) return false;
    found = found || k.cost(text, letters) < kReplaceCost;
  }
  return found;
}

}  // namespace cursiv::engine
