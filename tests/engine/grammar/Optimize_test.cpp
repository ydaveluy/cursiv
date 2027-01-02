#include "cursiv/engine/grammar/Optimize.hpp"

#include <algorithm>
#include <cstdint>
#include <string_view>
#include <utility>
#include <vector>

#include "cursiv/Check.hpp"
#include "cursiv/engine/grammar/Cfg.hpp"
#include "cursiv/engine/parser/Lr1.hpp"
#include "cursiv/grammar/GrammarSpec.hpp"
#include "support/Stages.hpp"

namespace {

using namespace cursiv::engine::gen;
using support::stages::lowered;
using support::stages::Postfix;

void folding_wrappers_preserves_the_entries_already_on_operands() {
  Cfg cfg;
  cfg.nonterminals = 3;
  const cursiv::engine::RowDesc row;
  cfg.rows.assign(3, &row);
  const auto inner = cfg.extended(kNone, 1), outer = cfg.extended(kNone, 2);
  const auto item = nonterminal(0), wrapper = nonterminal(1);
  const auto add = [&](std::uint32_t lhs, std::vector<Symbol> rhs,
                       std::uint32_t entry = kNone) {
    auto& p = cfg.productions.emplace_back();
    p.lhs = lhs;
    p.rhs = std::move(rhs);
    p.entry = entry;
  };
  add(0, {1});
  add(0, {item, 1}, inner);
  add(1, {item}, inner);
  add(2, {wrapper, wrapper, wrapper, wrapper, wrapper});
  cfg.productions.back().takes = {outer, kNone, outer, outer, outer};
  cfg.productionsOf = {{0, 1}, {2}, {3}};
  optimize(cfg);
  const auto& user = cfg.productions.back();
  const auto both = cfg.fuse(inner, outer);
  CHECK(user.rhs == std::vector<Symbol>(5, item));
  CHECK((user.takes ==
         std::vector<std::uint32_t>{both, inner, both, both, both}));
}

// A nullable wrapper folds only where the call and the next gap use its
// production's trivia.
void scoped_wrappers_keep_foreign_gaps() {
  Cfg cfg;
  cfg.nonterminals = 4;
  cfg.terminals.resize(4);
  cfg.regions.resize(2);
  const cursiv::engine::RowDesc row;
  cfg.rows.assign(4, &row);
  const auto base = cfg.extended(kNone, 1);
  const auto turn = cfg.extended(kNone, 2);
  const auto wrap = cfg.extended(kNone, 3);
  const Symbol item = nonterminal(1), wrapper = nonterminal(2);
  const auto add = [&](std::uint32_t lhs, std::vector<Symbol> rhs,
                       std::uint32_t entry = kNone) {
    Production& p = cfg.productions.emplace_back();
    p.lhs = lhs;
    p.rhs = std::move(rhs);
    p.entry = entry;
  };
  add(0, {nonterminal(3)});
  add(1, {}, base);
  add(1, {item, 1}, turn);
  add(2, {item}, wrap);
  add(3, {wrapper, 2, wrapper, 3, wrapper, wrapper});
  cfg.productions.back().scopes = {0, 1, 0, 0, 1, 0};
  cfg.productionsOf = {{0}, {1, 2}, {3}, {4}};
  CHECK(cfg.nullable()[1] && cfg.nullable()[2]);
  optimize(cfg);
  CHECK(cfg.nullable()[1] && cfg.nullable()[2]);
  const Production& user = cfg.productions.back();
  CHECK((user.scopes == std::vector<std::uint16_t>{0, 1, 0, 0, 1, 0}));
  CHECK((user.rhs == std::vector<Symbol>{wrapper, 2, item, 3, wrapper, item}));
  CHECK((user.takes ==
         std::vector<std::uint32_t>{kNone, kNone, wrap, kNone, kNone, wrap}));
}

// Productions that read and write alike become one, tested as either was, also
// through a nonterminal read alone. One that stands between two keeps them
// apart.
void alike_productions_become_one() {
  Cfg cfg;
  cfg.nonterminals = 9;
  cfg.terminals.resize(4);
  cfg.regions.resize(1);
  const auto add = [&](std::uint32_t lhs, std::vector<Symbol> rhs,
                       std::uint16_t ahead = 0, std::uint32_t rank = 0) {
    Production& p = cfg.productions.emplace_back();
    p.lhs = lhs;
    p.rhs = std::move(rhs);
    p.rank = rank;
    if (ahead != 0) p.tests.emplace_back().ahead = {ahead};
  };
  add(0, {nonterminal(1), nonterminal(3), nonterminal(4), nonterminal(5)});
  // The first alternative is the last one written.
  add(1, {nonterminal(2)}, 0, 1);
  add(1, {1});
  add(2, {1});
  add(2, {2});
  add(3, {nonterminal(6)});
  add(3, {nonterminal(7)}, 0, 1);
  add(4, {}, 1);
  add(4, {3}, 0, 1);
  add(4, {}, 2, 2);
  add(5, {1}, 1);
  add(5, {1}, 0, 1);
  add(6, {}, 1);
  add(7, {}, 2);
  cfg.index_productions();
  add(cfg.nonterminals++, {nonterminal(8)});
  cfg.productions.back().start = true;
  cfg.conditions.push_back(
      static_cast<std::uint32_t>(cfg.productions.size() - 1));
  const auto condition = cfg.conditions.size();
  add(8, {3});
  cfg.index_productions();
  optimize(cfg);
  // What `nt` reads, by rank: its symbols, and the tokens its tests name.
  using Reads =
      std::vector<std::pair<std::vector<Symbol>, std::vector<std::uint16_t>>>;
  const auto reads = [&](std::uint32_t nt) {
    Reads all(cfg.productionsOf[nt].size());
    for (const std::uint32_t p : cfg.productionsOf[nt]) {
      const Production& q = cfg.productions[p];
      auto& [symbols, ahead] = all[q.rank];
      symbols = q.rhs;
      for (const Test& test : q.tests)
        ahead.insert(ahead.end(), test.ahead.begin(), test.ahead.end());
    }
    return all;
  };
  CHECK((reads(1) == Reads{{{1}, {}}, {{2}, {}}}));
  CHECK(cfg.productionsOf[2].size() == 2);
  CHECK((reads(3) == Reads{{{}, {1, 2}}}));
  CHECK((reads(4) == Reads{{{}, {1}}, {{3}, {}}, {{}, {2}}}));
  CHECK((reads(5) == Reads{{{1}, {}}}));
  CHECK((reads(6) == Reads{{{}, {1}}}));
  const Production& asks = cfg.productions[cfg.conditions[condition - 1]];
  CHECK(asks.start && asks.rhs == std::vector<Symbol>{nonterminal(8)});
}

struct MixedGapCondition : cursiv::GrammarSpec {
  static constexpr auto digit = [](std::string_view text) -> std::size_t {
    return text.starts_with('1');
  };
  static constexpr auto gate = &(lit<"z"> | gap::line | (lit<"a"> + lit<"b">) |
                                 scan<digit> | lit<"a"> | lit<"z">);
  struct Root : rule<create<Postfix>(gate + lit<"z">)> {};
  using entry = Root;
};

void token_alternatives_keep_their_first_place_among_other_tests() {
  auto [image, cfg] = lowered<MixedGapCondition>();
  optimize(cfg);
  CHECK(std::ranges::any_of(cfg.productions, [](const Production& p) {
    const auto& t = p.tests;
    return t.size() == 3 && t[0].ahead.size() == 3 &&
           t[0].ahead[0] < t[0].ahead[1] && t[0].ahead[1] < t[0].ahead[2] &&
           t[1].gap == Test::Gap::line && t[2].condition != 0;
  }));
}

// Two comments that read one text, the second also passed by a scope, and two
// words, the second the most used.
struct TiedComments : cursiv::GrammarSpec {
  struct WS : terminal<some(s)> {};
  struct DOC : terminal<through(lit<"/**">, lit<"*/">)> {};
  struct NOTE : terminal<through(lit<"/*">, lit<"*/">)> {};
  struct Root : rule<lit<"a"> + many(lit<"b">) + lit<"b"> +
                     skip(ignore<WS, NOTE>, hide<DOC>, lit<"["> + lit<"]">)> {};
  using entry = Root;
  using ignored = WS;
  using hidden = list<DOC, NOTE>;
};

// The most used words come first; the terminals that may read one text keep
// their order.
void terminals_are_numbered_by_use() {
  auto [image, cfg] = lowered<TiedComments>();
  order_terminals(cfg, shift_counts(cfg));
  const auto place = [&](std::string_view name) {
    return std::ranges::find(cfg.terminals, name, &Terminal::name) -
           cfg.terminals.begin();
  };
  CHECK(place("DOC") < place("NOTE"));
  CHECK(place("'b'") < place("'a'"));
}

}  // namespace

int main() {
  folding_wrappers_preserves_the_entries_already_on_operands();
  scoped_wrappers_keep_foreign_gaps();
  alike_productions_become_one();
  token_alternatives_keep_their_first_place_among_other_tests();
  terminals_are_numbered_by_use();
  return cursiv::test::report("Optimize_test");
}
