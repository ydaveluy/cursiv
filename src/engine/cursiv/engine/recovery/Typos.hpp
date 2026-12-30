// A misspelling is repaired by reading its bytes again, never by rewriting
// them: how near the word stands to the keywords the state expects says which
// one it is read as, and at what cost.
#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace cursiv::engine {

struct Language;

// What a word read as a terminal it does not resemble costs: its deletion
// and the terminal's insertion. What reading text again costs at least, the
// least any edit does but a deletion at the cost of a span.
inline constexpr std::uint32_t kReplaceCost = 16;
inline constexpr std::uint32_t kRereadCost = 4;

// A terminal a word of that many bytes is read as.
struct Typo {
  std::uint32_t length = 0;
  std::uint16_t terminal = 0;
  std::uint32_t cost = 0;
};

// The words a language spells its keywords with.
class Keywords {
 public:
  explicit Keywords(const Language& language);

  // Those of `set` that `word` misspells, the cheapest first.
  [[nodiscard]] std::vector<Typo> near(std::string_view word,
                                       const std::uint64_t* set) const;
  // Whether `word` misspells one and is none itself.
  [[nodiscard]] bool misspelt(std::string_view word) const;

 private:
  // The word in lower case, and the letters it holds.
  struct Keyword {
    std::u32string text;
    std::string_view spelling;
    std::uint32_t letters;
    std::uint16_t terminal;

    // What reading `word`, in lower case and made of `held`, as this one costs,
    // up to `kReplaceCost`.
    [[nodiscard]] std::uint32_t cost(std::u32string_view word,
                                     std::uint32_t held) const;
  };
  std::vector<Keyword> _all;
};

}  // namespace cursiv::engine
