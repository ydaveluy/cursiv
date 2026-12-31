// What the tests of the generator's stages build: a grammar's image and its
// rules, its lexer, its tables and the sources written for them.
#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "cursiv/Check.hpp"
#include "cursiv/engine/generator/Generate.hpp"
#include "cursiv/engine/grammar/Cfg.hpp"
#include "cursiv/engine/grammar/GrammarImage.hpp"
#include "cursiv/engine/grammar/Lower.hpp"
#include "cursiv/engine/grammar/Optimize.hpp"
#include "cursiv/engine/grammar/Refused.hpp"
#include "cursiv/engine/grammar/View.hpp"
#include "cursiv/engine/lexer/LexAutomaton.hpp"
#include "cursiv/engine/parser/EmitDrive.hpp"
#include "cursiv/engine/parser/Lr1.hpp"
#include "cursiv/engine/parser/Pack.hpp"
#include "cursiv/grammar/GrammarSpec.hpp"
#include "cursiv/syntax-tree/AstNode.hpp"

namespace support::stages {

using namespace cursiv::engine::gen;

struct Postfix : cursiv::Extends<cursiv::AstNode> {
  Postfix* child = nullptr;
  bool marked = false;
};

struct Block : cursiv::Extends<cursiv::AstNode> {
  std::vector<Postfix*> items;
};

struct Binary : cursiv::Extends<cursiv::AstNode> {
  Binary* child = nullptr;
  std::string_view op;
};

struct UnitChains : cursiv::GrammarSpec {
  struct Base : rule<lit<"a"> | lit<"b"> | lit<"c"> | lit<"d">> {};
  struct Alias : rule<ref<Base>> {};
  struct Outer : rule<ref<Alias>> {};
  struct Root : rule<lit<"("> + ref<Outer> + lit<")">> {};
  using entry = Root;
};

template <class G>
struct Lowered {
  GrammarImage image = grammar_image<View<G>>();
  Cfg cfg = lower(image);
};

template <class G>
Lowered<G> lowered() {
  return {};
}

inline LexDfa lexer_of(GrammarImage& image, const Cfg& cfg) {
  LexAutomatonBuilder lexer(image);
  for (std::uint16_t t = 1; t < cfg.terminals.size(); ++t)
    lexer.add(t, cfg.terminals[t]);
  return std::move(lexer).build(cfg.terminals.size());
}

inline Packed plain_tables(GrammarImage& image, Cfg& cfg) {
  optimize(cfg);
  LexAutomatonBuilder lexer(image);
  for (std::uint16_t t = 1; t < cfg.terminals.size(); ++t)
    lexer.add(t, cfg.terminals[t]);
  for (Production& p : cfg.productions)
    for (Test& test : p.tests)
      if (test.gapPattern != kNoImage)
        test.gapMonitor =
            lexer.pattern(test.gapPattern, test.gap == Test::Gap::has);
  auto dfa = std::move(lexer).build(cfg.terminals.size());
  split_leads(cfg);
  auto rivals = lex_rivals(image, cfg, dfa);
  shadow_tests(cfg, rivals.reads);
  return pack(cfg, std::move(dfa), std::move(rivals));
}

// No text that two terminals of `cfg` share.
inline LexRivals no_rivals(const Cfg& cfg) {
  const std::vector<RivalRow> none(cfg.terminals.size());
  LexRivals rivals;
  rivals.reads = rivals.takes = rivals.tells = none;
  return rivals;
}

template <class G>
Packed plain_tables() {
  auto [image, cfg] = lowered<G>();
  return plain_tables(image, cfg);
}

// Whether `G` is refused, with `why` in the message.
template <class G>
bool refused(std::string_view why) {
  try {
    (void)plain_tables<G>();
    return false;
  } catch (const Refused& error) {
    CHECK(std::string_view(error.what()).find(why) != std::string_view::npos);
    return true;
  }
}

// The units emitted for `cfg`, each by its name.
inline std::map<std::string, std::string, std::less<>> emitted(
    const Cfg& cfg, const Packed& tables) {
  std::map<std::string, std::string, std::less<>> units;
  emit_drive(cfg, tables, {},
             [&](std::string_view name, std::string_view text) {
               units[std::string(name)] += text;
             });
  return units;
}

}  // namespace support::stages
