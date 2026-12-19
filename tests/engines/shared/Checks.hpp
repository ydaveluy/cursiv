// What the shared cases check a reading with: a text against the one a case
// expects, shown with the engine and the input where they differ, a value of
// exactly one class, and the trivia leaves it keeps.
#pragma once

#include <cstdio>
#include <string_view>
#include <vector>

#include "cursiv/Check.hpp"
#include "cursiv/syntax-tree/AstNode.hpp"
#include "cursiv/syntax-tree/ParseResult.hpp"

inline void same_text(const char* engine, std::string_view input,
                      std::string_view got, std::string_view expected) {
  if (got != expected)
    std::printf("  [%s] %.*s\n    got      %.*s\n    expected %.*s\n", engine,
                static_cast<int>(input.size()), input.data(),
                static_cast<int>(got.size()), got.data(),
                static_cast<int>(expected.size()), expected.data());
  CHECK(got == expected);
}

template <class T>
const T* exactly(const cursiv::ParseResult& r) {
  return r.value != nullptr && r.value->type == &cursiv::kAstTypeTag<T>
             ? static_cast<const T*>(r.value)
             : nullptr;
}

// The hidden leaves of a reading's tree, in text order.
inline std::vector<cursiv::NodeId> hidden_leaves(const cursiv::ParseResult& r) {
  std::vector<cursiv::NodeId> leaves;
  for (cursiv::NodeId id = 0; id < r.cst().size(); ++id)
    if (r.cst()[id].isHidden() && r.cst()[id].subtreeSize == 1)
      leaves.push_back(id);
  return leaves;
}
