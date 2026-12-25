// What the shared cases check a reading with: a text read clean or refused,
// shown where it is not, a text against the one a case expects, a value of
// exactly one class, the parents and spans of its tree, and its trivia leaves.
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string_view>
#include <vector>

#include "cursiv/Check.hpp"
#include "cursiv/parser/Parser.hpp"
#include "cursiv/syntax-tree/AstNode.hpp"
#include "cursiv/syntax-tree/AstReflection.hpp"
#include "cursiv/syntax-tree/Cst.hpp"
#include "cursiv/syntax-tree/ParseResult.hpp"

inline void same_text(std::string_view input, std::string_view got,
                      std::string_view expected) {
  if (got != expected)
    std::printf("  %.*s\n    got      %.*s\n    expected %.*s\n",
                static_cast<int>(input.size()), input.data(),
                static_cast<int>(got.size()), got.data(),
                static_cast<int>(expected.size()), expected.data());
  CHECK(got == expected);
}

// Read whole, with a tree and nothing said.
inline bool clean(const cursiv::ParseResult& r) {
  return r && r.diagnostics.empty();
}

inline void show_text(const char* fault, std::string_view text) {
  std::printf("  %s: %.*s\n", fault,
              static_cast<int>(std::min<std::size_t>(text.size(), 100)),
              text.data());
}

// Reads a text that must read clean. The result borrows the text.
inline cursiv::ParseResult read_clean(const cursiv::Parser& parser,
                                      std::string_view text) {
  auto r = parser.parse(text, cursiv::kNoCancel);
  if (!clean(r)) show_text("not read clean", text);
  CHECK(clean(r));
  return r;
}

// Checks that a text is refused or repaired.
inline void rejects(const cursiv::Parser& parser, std::string_view text) {
  const auto r = parser.parse(text, cursiv::kNoCancel);
  const bool refused = !r.accepted || !r.diagnostics.empty();
  if (!refused) show_text("not refused", text);
  CHECK(refused);
}

template <class T>
const T* exactly(const cursiv::ParseResult& r) {
  return r.value != nullptr && r.value->type == &cursiv::kAstTypeTag<T>
             ? static_cast<const T*>(r.value)
             : nullptr;
}

// Each node of the tree knows its parent and stands inside its span.
inline void check_tree(const cursiv::AstReflection& reflection,
                       const cursiv::Cst& cst, const cursiv::AstNode& node,
                       const cursiv::AstNode* parent) {
  CHECK(node.parent == parent && node.cstNodeId < cst.size());
  if (node.cstNodeId >= cst.size()) return;
  const auto& span = cst[node.cstNodeId];
  if (parent != nullptr && parent->cstNodeId < cst.size()) {
    const auto& outer = cst[parent->cstNodeId];
    CHECK(outer.begin <= span.begin && span.end <= outer.end);
  }
  reflection.visitProperties(
      node, [&](std::string_view, std::uint32_t, cursiv::AstNode& child) {
        check_tree(reflection, cst, child, &node);
      });
}

// The hidden leaves of a reading's tree, in text order.
inline std::vector<cursiv::NodeId> hidden_leaves(const cursiv::ParseResult& r) {
  std::vector<cursiv::NodeId> leaves;
  for (cursiv::NodeId id = 0; id < r.cst().size(); ++id)
    if (r.cst()[id].isHidden() && r.cst()[id].subtreeSize == 1)
      leaves.push_back(id);
  return leaves;
}
