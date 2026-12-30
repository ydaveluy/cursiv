// A literal with its own boundary: `hello` may not be followed by `;`. The word
// it is misspelt as is one a repair reads.

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "cursiv/Check.hpp"
#include "cursiv/engine/parser/Language.hpp"
#include "cursiv/engine/recovery/Typos.hpp"
#include "cursiv/parser/Parser.hpp"
#include "cursiv/syntax-tree/ParseDiagnostic.hpp"
#include "optionals/generated/OptionalsG/Module.hpp"
#include "optionals/generated/OptionalsG/Table.hpp"

namespace g = topt::generated::OptionalsG;

namespace {

// How many diagnostics of `kind` the parse reported.
std::size_t said(std::string_view text, cursiv::DiagnosticKind kind) {
  static const std::unique_ptr<cursiv::Parser> parser = g::createParser();
  const cursiv::ParseResult result = parser->parse(text, cursiv::kNoCancel);
  std::size_t n = 0;
  for (const cursiv::ParseDiagnostic& d : result.diagnostics)
    n += d.kind == kind ? 1u : 0u;
  return n;
}

void a_word_is_told_by_its_distance_to_the_keywords() {
  const cursiv::engine::Keywords keywords({g::kTables, g::kAst, g::kGrammar});
  const std::vector<std::uint64_t> all(g::kTables.followWords, ~0ull);
  // What the nearest keyword costs, 0 where there is none.
  const auto cost = [&](std::string_view word) {
    const auto found = keywords.near(word, all.data());
    return found.empty() ? 0u : found.front().cost;
  };
  for (const auto word : {"hllo", "hell", "xello", "helllo", "ehllo", "HELLO"})
    CHECK(cost(word) == cursiv::engine::kRereadCost);
  // Two faults cost more, and need six letters to say what they are.
  CHECK(cost("hezllx") == 12);
  CHECK(cost("hxlxo") == 0);
  CHECK(keywords.misspelt("helxo"));
  CHECK(!keywords.misspelt("hello"));
  // One stray byte or blank inside the word is its only fault.
  for (const auto text : {"he llo x", "he\tllo x", "he@llo x"})
    CHECK(said(text, cursiv::DiagnosticKind::Replaced) == 1);
}

}  // namespace

void torture_boundary() {
  a_word_is_told_by_its_distance_to_the_keywords();
  // Spelled right: no diagnostic.
  CHECK(said("hello x", cursiv::DiagnosticKind::Replaced) == 0);
  CHECK(said("hello x", cursiv::DiagnosticKind::Deleted) == 0);
  // Misspelled, and the boundary is clear: one repair, and it is the word.
  CHECK(said("helxo x", cursiv::DiagnosticKind::Replaced) == 1);
  // Before a byte the boundary refuses it is told all the same, but a word
  // spelled right is no misspelling.
  CHECK(said("helxo; x", cursiv::DiagnosticKind::Replaced) == 1);
  CHECK(said("hello; x", cursiv::DiagnosticKind::Replaced) == 0);
}
