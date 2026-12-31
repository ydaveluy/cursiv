// A language as its generated source states it: the tables of its parser, of
// its tree builder and of its grammar's answers, all constant.
#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

#include "cursiv/engine/ast/AstBuilder.hpp"
#include "cursiv/engine/grammar/GrammarWord.hpp"
#include "cursiv/engine/parser/Tables.hpp"

namespace cursiv::engine {

// A record's first member (`feature`) and text rule (`rule`) are `names` ids, 0
// for none. From `writes`, `members` holds names up to `fills`, then owners
// separated by 0; a nested member is `kNoIndex` and the action that writes it.
struct ElementFacts {
  std::uint16_t feature = 0;
  std::uint16_t rule = 0;
  std::uint32_t writes = 0;
  std::uint32_t fills = 0;
  std::uint32_t end = 0;
  // A data rule converts what the record spans.
  bool dataRule = false;
  // A named terminal read the record's leaf.
  bool terminal = false;
  // The leaf reads its words in any letter case.
  bool folds = false;
  // The text written on the use of a word the record's leaf reads, where the
  // word's uses say several.
  std::string_view doc;
};

// A terminal as an editor names it: a rule's name, a literal's spelling.
struct TerminalFacts {
  std::string_view name;
  std::string_view doc;
  std::span<const std::string_view> spellings{};
};

// Elements that say alike share one of `elements`: element `e` says
// `elements[elementOf[e]]`.
struct GrammarFacts {
  const ElementFacts* elements = nullptr;
  const std::uint16_t* elementOf = nullptr;
  std::uint32_t elementCount = 0;
  const std::uint16_t* members = nullptr;
  // Every name an element gives, the empty one first.
  const std::string_view* names = nullptr;
  std::span<const TerminalFacts> terminals = {};
  std::span<const GrammarWord> words = {};
  // What the literals that read `text` say together, none where none does.
  [[nodiscard]] std::optional<GrammarWord> spelled(
      std::string_view text) const noexcept;
  // What element `e` says, null past the last.
  [[nodiscard]] const ElementFacts* element(std::uint32_t e) const noexcept {
    return e < elementCount ? &elements[elementOf[e]] : nullptr;
  }
};

struct Language {
  const Tables& tables;
  const AstTables& ast;
  const GrammarFacts& grammar;
};

}  // namespace cursiv::engine
