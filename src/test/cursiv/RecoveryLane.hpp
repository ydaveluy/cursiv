// How a parser repairs broken texts: a folder of them compared with its
// reference, and every one-byte mutation of a valid one.
#pragma once

#include <cstddef>
#include <source_location>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "cursiv/parser/Parser.hpp"
#include "cursiv/syntax-tree/CstNode.hpp"
#include "cursiv/syntax-tree/ParseResult.hpp"
#include "cursiv/text/TextOffset.hpp"

namespace cursiv::test {

// A text as the parser reads it, once repaired.
struct RepairedText {
  // The visible leaves of the tree.
  std::vector<std::string> tokens;
  // The spans the repair skipped.
  std::vector<std::pair<TextOffset, TextOffset>> skipped;
  // One per diagnostic: `rep:end@12<Expecting 'end' but found 'en'.>`.
  std::vector<std::string> diagnostics;
  bool accepted = false;
  bool recovered = false;
  // The tree reaches the last byte that is not blank.
  bool covered = false;
};

// Parses a text, checking its tree like `expectValidTree`.
[[nodiscard]] RepairedText repairedText(
    const Parser& parser, std::string_view text,
    const std::source_location& at = std::source_location::current());

// Checks how the parser repairs the documents of `folder` that have the
// extension of `valid`, the one they were broken from. The answers are compared
// with `REFERENCE.txt` in that folder, or replace it when `write` is set. Ends
// with `mutationOracle` on the valid document.
void expectRepairs(
    const Parser& parser, const std::string& folder, std::string_view valid,
    bool write = false,
    const std::source_location& at = std::source_location::current());

// Checks that the parser accepts every one-byte mutation of a valid text, with
// a valid tree that reaches its last byte.
void mutationOracle(
    const Parser& parser, std::string_view text,
    const std::source_location& at = std::source_location::current());

namespace detail {

// Text a repair skipped: a recovered leaf read as nothing of the grammar.
inline bool skipped_leaf(const CstNode& n) {
  return n.isRecovered() && n.element() == kSkippedElement;
}

[[nodiscard]] RepairedText repaired(const Grammar& grammar,
                                    const ParseResult& result,
                                    std::string_view text);

// The row of one text in a reference: the verdict, the tokens kept out of
// those of the valid text, and what the repair did.
[[nodiscard]] std::string reference_row(std::string_view name,
                                        const RepairedText& text,
                                        const RepairedText& valid);

void check_reference(const std::string& folder, const std::string& rows,
                     bool write, const std::source_location& at);

}  // namespace detail

}  // namespace cursiv::test
