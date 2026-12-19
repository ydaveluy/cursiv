// A valid document read once, the reference each faulted copy is compared
// with: its text, its parse, and its tokens -- the visible leaves that carry
// bytes, in document order. Neither copyable nor movable: the parse borrows
// the text.
#pragma once

#include <cstddef>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "cursiv/grammar/Grammar.hpp"
#include "cursiv/parser/Parser.hpp"
#include "cursiv/syntax-tree/Cst.hpp"
#include "cursiv/syntax-tree/CstLeaf.hpp"
#include "cursiv/syntax-tree/ParseResult.hpp"

namespace cursiv::recovery_metric {

struct RepairTwin {
  std::string text;
  ParseResult result;
  std::vector<CstLeaf> tokens;
  // Per token: spelled by the grammar rather than read by a named terminal.
  std::vector<bool> literal;
  // Trivia that carries bytes: comments, and blanks a grammar records.
  std::vector<CstLeaf> hidden;

  explicit RepairTwin(std::string t) : text(std::move(t)) {}
  RepairTwin(const RepairTwin&) = delete;
  RepairTwin& operator=(const RepairTwin&) = delete;

  // Null unless the parse takes the text clean and builds a tree: a twin
  // that needs a repair of its own measures nothing.
  [[nodiscard]] static std::unique_ptr<RepairTwin> read(const Parser& parser,
                                                        std::string text) {
    auto twin = std::make_unique<RepairTwin>(std::move(text));
    twin->result = parser.parse(twin->text, cursiv::kNoCancel);
    const Cst& cst = twin->result.cst();
    if (!cst.accepted() || cst.recovered() || twin->result.value == nullptr)
      return nullptr;
    const Grammar* grammar = cst.grammar();
    cst.visitLeaves([&](const CstLeaf& leaf) {
      if (leaf.begin == leaf.end) return;
      if (leaf.hidden) {
        twin->hidden.push_back(leaf);
        return;
      }
      twin->tokens.push_back(leaf);
      twin->literal.push_back(grammar == nullptr ||
                              grammar->recordIsLiteral(cst[leaf.id]));
    });
    return twin;
  }

  [[nodiscard]] std::string_view spelling(std::size_t token) const {
    const CstLeaf& t = tokens[token];
    return std::string_view(text).substr(t.begin, t.end - t.begin);
  }
};

}  // namespace cursiv::recovery_metric
