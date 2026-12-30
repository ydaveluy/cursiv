#pragma once

#include <cstddef>
#include <span>
#include <string>
#include <string_view>

#include "cursiv/utils/Cancellation.hpp"

// The grammar as readable text at runtime: all of it, or a rule with every
// rule it reaches, in the format of `GRAMMAR.txt`.

namespace cursiv {

// Written by the generator: its views are of constants.
struct GrammarSource {
  struct Rule {
    std::string_view name;
    std::string_view text;
    // The rules it uses, by index.
    std::span<const std::size_t> dependencies;
  };

  // Byte for byte the committed `GRAMMAR.txt`.
  std::string_view text;
  // In order of first appearance, the entry rule first.
  std::span<const Rule> rules;

  // The rule and every rule it reaches, in order of first appearance; empty
  // when no rule bears the name.
  [[nodiscard]] std::string ruleClosure(
      std::string_view name, const CancellationToken& token = kNoCancel) const;
};

}  // namespace cursiv
