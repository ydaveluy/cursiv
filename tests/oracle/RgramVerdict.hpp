// What the oracle reads in a document: whether the grammar derives it, and
// its tree where it has exactly one.
#pragma once

#include <string>

namespace cursiv {

struct RgramVerdict {
  // Derived by the longest token at each place: the parser must read it.
  bool accepted = false;
  // Derived by the tokens of some reading: the parser may read it, as two
  // readings of an ambiguity each read their own.
  bool derived = false;
  // Spelled as `support::ast_of` spells a tree; empty where the text has
  // several, or where no tree was asked for.
  std::string tree{};
};

}  // namespace cursiv
