#include "cursiv/engine/parser/Prefixes.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include "cursiv/Check.hpp"
#include "cursiv/engine/grammar/Cfg.hpp"
#include "cursiv/engine/grammar/Refused.hpp"
#include "cursiv/engine/parser/Bits.hpp"
#include "cursiv/engine/parser/Lr1.hpp"
#include "cursiv/engine/parser/Pack.hpp"
#include "cursiv/engine/parser/Tables.hpp"
#include "cursiv/grammar/GrammarSpec.hpp"
#include "support/Stages.hpp"

namespace {

using namespace cursiv::engine::gen;
using support::stages::lowered;
using support::stages::plain_tables;

using cursiv::engine::PrefixPlan;

// An automaton written by hand, of one mode at first, and what its predictions
// read of it.
struct Hand {
  Cfg cfg;
  Packed packed;
  // The state of the grammar's automaton behind each, empty where not given.
  std::vector<LrState> lr;
  std::vector<std::vector<std::uint32_t>> predecessors;

  explicit Hand(std::size_t terminals) {
    cfg.terminals.resize(terminals);
    packed.modeTerminals.assign(1, Bits(terminals + 1));
    packed.modeTies.resize(1);
  }

  // The prediction of cell `cell`, whose arms are the actions of `state`, each
  // taking the terminal `told` names, if any.
  PrefixPredictions predict(std::uint32_t state, std::uint32_t cell,
                            std::span<const std::uint16_t> told = {}) {
    lr.resize(packed.states.size());
    predecessors.assign(packed.states.size(), {});
    for (std::uint32_t s = 0; s < packed.states.size(); ++s) {
      packed.states[s].lr = &lr[s];
      packed.states[s].root = s;
      for (PackedAction& action : packed.states[s].actions)
        if (action.kind == PackedAction::Kind::reread)
          action.again = true;
        else if (action.kind == PackedAction::Kind::shift)
          predecessors[action.value].push_back(s);
        else if (action.kind == PackedAction::Kind::reduce)
          action.gives = std::ranges::any_of(
              cfg.productions[action.value].tests, &Test::rereads);
    }
    for (const auto& gotos : packed.gotos)
      for (const PackedGoto& site : gotos)
        predecessors[site.target].push_back(site.from);
    PrefixPredictions out(packed, predecessors);
    prefix_predictions(out, cfg, packed, state, cell,
                       packed.states[state].actions, told);
    return out;
  }
};

PrefixPlan plan_over(const PrefixPredictions::Decision& decision,
                     std::uint32_t state) {
  const auto at = std::ranges::find(decision.contexts, state,
                                    [](const auto& c) { return c.first; });
  return at == decision.contexts.end() ? decision.fallback : at->second;
}

// What the row of shifts of `arm` tells of `terminal`.
unsigned shift_of(const PrefixPredictions& out,
                  const cursiv::engine::PrefixArm& arm, std::size_t terminal) {
  const auto width = out.cache.shifts.begin()->first.size();
  return out.shifts[arm.shifts * width + terminal];
}

PrefixPredictions::Decision decision_of(const PrefixPredictions& out,
                                        std::uint32_t cell) {
  const auto way = out.cells.at(cell);
  return std::ranges::find(out.ways, way,
                           [](const auto& w) { return w.second; })
      ->first;
}

// The arm of a cell's first look that may take any token, none where its arms
// are all known.
std::optional<std::uint32_t> open_arm(const PrefixPredictions& out) {
  if (out.looks.empty()) return {};
  const auto& last = out.looks.front().arms.back();
  if (last.mode != cursiv::engine::kSameMode) return {};
  return last.arm;
}

// Where its condition fails, the token of an arm may be read again: the arm can
// be told, never ruled out.
void a_doubted_condition_refuses_no_token() {
  Hand hand(4);
  auto& [cfg, p, lr, before] = hand;
  cfg.productions.resize(2);
  cfg.productions[1].lhs = 1;
  p.states.resize(6);
  p.gotos = {{{0, 4}}, {{0, 5}}};
  using enum PackedAction::Kind;
  p.states[0].actions = {{1, reduce, 0}, {1, reduce, 1}};
  p.states[1].actions = {{2, shift, 3}};
  p.states[2].actions = {{3, shift, 3}};
  p.states[4].actions = {{1, shift, 1}};
  p.states[4].actions[0].gap = cursiv::engine::kNoGap;
  p.states[5].actions = {{1, shift, 2}};
  const auto predict = [&] { return hand.predict(0, 12); };
  CHECK(!open_arm(predict()));
  for (const auto s : {4, 5}) p.states[s].actions.push_back({1, reread});
  const auto out = predict();
  CHECK(open_arm(out) == 0u);
  const auto& arms = out.looks.front().arms;
  CHECK(arms.size() == 2 && shift_of(out, arms[0], 2) == 0 &&
        shift_of(out, arms[1], 2) == 2 && shift_of(out, arms[1], 3) == 2);
  // Two arms that may take any token leave nothing to tell.
  p.states[5].actions[0].gap = cursiv::engine::kNoGap;
  CHECK(predict().cells.empty());
}

void an_arm_of_tied_terminals_names_the_one_it_takes() {
  Hand hand(5);
  auto& [cfg, p, lr, before] = hand;
  p.states.resize(4);
  using enum PackedAction::Kind;
  p.states[0].actions = {{1, shift, 1}, {2, shift, 2}, {2, shift, 2}};
  p.states[1].actions = {{3, shift, 3}};
  p.states[2].actions = {{4, shift, 3}};
  constexpr std::uint16_t told[]{cursiv::engine::kNoToken, 1, 2};
  const auto out = hand.predict(0, 8, told);
  CHECK(std::ranges::equal(out.looks.front().arms, told, {},
                           &cursiv::engine::PrefixArm::terminal));
}

void a_refused_arm_leaves_the_split() {
  Hand hand(4);
  auto& [cfg, p, lr, before] = hand;
  cfg.productions.resize(1);
  p.states.resize(6);
  p.gotos = {{{4, 2}, {5, 3}}};
  using enum PackedAction::Kind;
  p.states[0].actions = {{1, shift, 1}, {1, reduce, 0}};
  p.states[0].actions[1].frames = 1;
  p.states[1].actions = p.states[2].actions = {{1, shift, 1}};
  p.states[3].actions = {{2, shift, 1}};
  p.states[4].actions = p.states[5].actions = {{3, shift, 0}};
  auto out = hand.predict(0, 8);
  // Over state 5 the reduction leads where the held token is refused.
  const auto choice = decision_of(out, 8);
  CHECK(plan_over(choice, 5) == PrefixPlan{0, cursiv::engine::kPlanArm});
  CHECK(plan_over(choice, 4) == PrefixPlan{});
}

void a_shared_reader_needs_a_terminal_that_separates_its_arms() {
  Hand hand(5);
  auto& [cfg, p, lr, before] = hand;
  p.states.resize(4);
  using enum PackedAction::Kind;
  p.states[0].actions = {{1, shift, 1}, {1, shift, 2}};
  p.states[1].actions = {{3, shift, 3}};
  p.states[2].actions = {{2, shift, 3}, {3, shift, 3}};
  const auto predict = [&] { return hand.predict(0, 8); };
  CHECK(decision_of(predict(), 8).fallback.kind == cursiv::engine::kPlanLook);
  p.states[2].actions[0].gap = cursiv::engine::kNoGap;
  const auto guarded = predict();
  CHECK(guarded.looks.size() == 1 &&
        decision_of(guarded, 8).fallback.kind == cursiv::engine::kPlanLook);
  cfg.newline = 2;
  cfg.terminals[2].newline = true;
  const auto tied = predict();
  CHECK(tied.cells.empty() && tied.looks.empty() && tied.shifts.empty());
  p.states[1].actions.push_back({4, shift, 3});
  const auto apart = predict();
  CHECK(apart.looks.size() == 1 &&
        apart.shifts.size() == 2 * (cfg.terminals.size() + 1));
  for (std::size_t i = cfg.newline; i < apart.shifts.size();
       i += cfg.terminals.size() + 1)
    CHECK(apart.shifts[i] == 1);

  cfg.productions.emplace_back();
  p.gotos.resize(1);
  for (auto state : {1, 2})
    for (auto& a : p.states[state].actions) a = {a.terminal, reduce, 0};
  CHECK(predict().cells.empty());
  cfg.terminals[2].newline = false;
  cfg.newline = 0;
  CHECK(decision_of(predict(), 8).fallback.kind == cursiv::engine::kPlanLook);
}

struct LayoutEndings : cursiv::GrammarSpec {
  static constexpr auto payload = [](std::string_view text) -> std::size_t {
    return text.starts_with('!') ? 1u : 0u;
  };
  struct Mixed : terminal<lit<"ab"> | (lit<"@"> + scan<payload>)> {};
  struct Guarded : terminal<lit<"q\n"> + &lit<"!">> {};
  static constexpr auto indent_open = lit<"<"> | lit<"(">;
  struct Root : rule<lit<"a\r"> | lit<"b\n"> | lit<"x\ny"> | ref<Guarded> |
                     ref<Mixed> | indent_open | (indent + dedent)> {};
  using entry = Root;
};

void indentation_depends_on_the_shift_and_the_next_reader() {
  auto [image, grammar] = lowered<LayoutEndings>();
  const auto tables = plain_tables(image, grammar);
  const std::vector<std::vector<std::uint32_t>> before(tables.states.size());
  PrefixPredictions read(tables, before);
  prefix_predictions(read, grammar, tables, 0, 0,
                     std::span(tables.states[0].actions).first(1));
  const Bits& endsLine = read.cache.endsLine;
  CHECK(endsLine.test(grammar.dedent));
  CHECK(!endsLine.test(grammar.indent));
  for (std::size_t t = 1; t < grammar.terminals.size(); ++t) {
    const auto& term = grammar.terminals[t];
    if (term.literal())
      CHECK(endsLine.test(t) ==
            (term.text.back() == '\r' || term.text.back() == '\n'));
    if (term.name == "Mixed" || term.name == "Guarded") CHECK(endsLine.test(t));
  }

  Hand hand(9);
  auto& [cfg, p, lr, entered] = hand;
  cfg.indent = 4;
  cfg.dedent = 5;
  cfg.newline = 3;
  for (const int line : {3, 7}) cfg.terminals[line].newline = true;
  cfg.terminals[8].newlineIn = true;
  p.newlineIn = 0;
  p.states.resize(4);
  using enum PackedAction::Kind;
  p.states[0].actions = {{1, shift, 1}, {1, shift, 2}};
  p.states[1].actions = {{2, shift, 3}, {5, shift, 3}};
  p.states[2].actions = {{6, shift, 3}};
  const auto predict = [&] { return hand.predict(0, 8); };
  p.states[1].indents = true;
  const auto safe = predict();
  CHECK(safe.cells.contains(8));
  CHECK(shift_of(safe, safe.looks.front().arms.front(), 0) == 1);
  for (auto& action : p.states[0].actions) action.terminal = cfg.dedent;
  CHECK(predict().cells.empty());
  for (auto& action : p.states[0].actions) action.terminal = 1;
  p.acceptSets = {{{.term = 1, .back = 1}}};
  CHECK(open_arm(predict()) == 0u);
  p.states[1].indents = false;
  CHECK(!open_arm(predict()) && predict().cells.contains(8));
  p.states[2].actions.push_back({7, shift, 3});
  CHECK(open_arm(predict()) == 1u);
}

void a_uniform_goto_can_predict_below_the_known_stack() {
  Hand hand(5);
  auto& [cfg, p, lr, before] = hand;
  auto& rule = cfg.productions.emplace_back();
  rule.lhs = 0;
  rule.rhs = {4, 4};
  p.states.resize(9);
  p.gotos = {{{6, 2}, {7, 2}}};
  using enum PackedAction::Kind;
  p.states[4].actions = {{1, shift, 1}, {1, reduce, 0}};
  p.states[4].actions[1].frames = 2;
  p.states[1].actions = {{2, shift, 8}};
  p.states[2].actions = {{1, shift, 3}};
  p.states[3].actions = {{3, shift, 8}};
  p.states[5].actions = {{4, shift, 4}};
  for (auto from : {6, 7}) p.states[from].actions = {{4, shift, 5}};
  const auto decision = [&] {
    auto out = hand.predict(4, 12);
    out.share();
    return decision_of(out, 12);
  };
  CHECK(decision().depth == 0);
  p.states[2].actions.push_back({4, shift, 3});
  // A condition leaves the arm in play: the next token still separates it.
  rule.tests.emplace_back();
  p.states[4].actions[0].gap = cursiv::engine::kNoGap;
  CHECK(decision().fallback.kind == cursiv::engine::kPlanLook);
  rule.tests.clear();
  p.states[4].actions[0].gap = cursiv::engine::kAnyGap;
  p.gotos[0].back().target = 8;
  const auto contextual = decision();
  CHECK(contextual.depth == 2 && contextual.contexts.size() == 1);

  // The first item and later items reduce to the same list at different
  // heights.
  auto& list = cfg.productions.emplace_back();
  list.lhs = 1;
  list.rhs = {nonterminal(1), nonterminal(0)};
  p.gotos = {{{2, 10}, {6, 9}}, {{6, 2}}};
  p.states[2].actions.back().value = 5;
  p.states[7].actions.clear();
  p.states.resize(11);
  p.states[9].reduce = p.states[10].reduce = 1;
  p.states[9].height = 1;
  p.states[10].height = 2;
  CHECK(decision().depth == 0);
  lr.resize(p.states.size());
  lr[10].named = {1};
  CHECK(decision().depth == 2);
}

void a_prediction_reads_each_state_its_reductions_uncover() {
  Hand hand(5);
  auto& [cfg, p, lr, before] = hand;
  cfg.productions.resize(2);
  cfg.productions[1].lhs = 1;
  p.states.resize(13);
  p.gotos = {{{5, 2}, {6, 3}}, {{7, 9}, {8, 10}}};
  using enum PackedAction::Kind;
  p.states[7].actions = {{4, shift, 5}, {3, shift, 6}};
  p.states[8].actions = {{4, shift, 5}};
  p.states[5].actions = p.states[6].actions = {{4, shift, 4}};
  p.states[4].actions = {{1, shift, 1}, {1, reduce, 0}};
  p.states[4].actions[1].frames = 1;
  p.states[2].actions = {{1, reduce, 1}};
  p.states[2].actions[0].frames = 2;
  for (auto from : {3, 9}) p.states[from].actions = {{1, shift, 11}};
  p.states[10].actions = {{1, shift, 12}};
  p.states[11].actions = {{3, shift, 0}};
  p.states[1].actions = p.states[12].actions = {{2, shift, 0}};
  auto out = hand.predict(4, 7);
  out.share();
  const auto first = decision_of(out, 7);
  CHECK(first.depth == 1 && out.ways.size() == 2);
  // Under state 5, the state below decides; under state 6, the next token.
  const auto way = std::ranges::find_if(
      out.ways, [](const auto& w) { return w.first.depth == 2; });
  CHECK(way != out.ways.end());
  const PrefixPlan told{0, cursiv::engine::kPlanLook};
  const PrefixPlan further{way->second, cursiv::engine::kPlanWay};
  CHECK(first.fallback == further && first.contexts.size() == 1 &&
        first.contexts[0] == std::pair{6u, told});
  CHECK(way->first.fallback == PrefixPlan{} &&
        way->first.contexts.size() == 1 &&
        way->first.contexts[0] == std::pair{7u, told});
}

void nested_choices_keep_their_outer_arm() {
  Hand hand(7);
  auto& [cfg, p, lr, before] = hand;
  cfg.productions.resize(4);
  for (std::uint32_t i = 0; i < 4; ++i) cfg.productions[i].lhs = i;
  cfg.productions[3].tests.emplace_back().ahead = {5};
  p.states.resize(9);
  p.gotos = {{{0, 1}}, {{1, 4}}, {{2, 7}}, {{5, 3}}};
  using enum PackedAction::Kind;
  p.states[0].actions = {{1, reduce, 0}, {1, shift, 3}};
  p.states[1].actions = {{1, shift, 2}, {1, reduce, 1}};
  p.states[2].actions = {{2, shift, 8}, {4, shift, 8}, {6, reduce, 2}};
  p.states[3].actions = {{4, shift, 8}, {5, shift, 8}, {6, shift, 8}};
  p.states[4].actions = {{1, shift, 5}};
  p.states[5].actions = {{3, shift, 8}, {4, shift, 8}, {5, reduce, 3}};
  const auto predict = [&] { return hand.predict(0, 10); };
  const auto out = predict();
  CHECK(decision_of(out, 10).fallback.code == 0);
  const auto& readers = out.looks.front().arms;
  CHECK(readers.size() == 3 && readers[0].arm == 0 && readers[1].arm == 0 &&
        readers[2].arm == 1);
  const auto takes = [&](std::size_t reader, std::size_t terminal) {
    return shift_of(out, readers[reader], terminal) == 2;
  };
  CHECK(takes(0, 2) && !takes(0, 3) && takes(0, 4) && !takes(0, 6));
  CHECK(!takes(1, 2) && takes(1, 3) && takes(1, 4) && takes(1, 5));
  CHECK(!takes(2, 2) && !takes(2, 3) && takes(2, 5) && takes(2, 6));
  auto& actions = p.states[0].actions;
  actions.insert(actions.begin() + 1, 64, {1, shift, 8});
  const auto wide = predict();
  CHECK(decision_of(wide, 10).fallback.code == 0);
  CHECK(decision_of(wide, 10).fallback.kind == cursiv::engine::kPlanLook);
  const auto& distant = wide.looks.front().arms;
  CHECK(distant.back().arm == 65 && shift_of(wide, distant.back(), 6) == 2);
  actions.insert(actions.end() - 1, 65535 - distant.back().arm, {1, shift, 8});
  CHECK(predict().looks.front().arms.back().arm == 65535);
  actions.insert(actions.end() - 1, {1, shift, 8});
  try {
    (void)predict();
    CHECK(false);
  } catch (const Refused& error) {
    CHECK(std::string_view(error.what()) ==
          "too many arms in a prediction cell");
  }
  actions.erase(actions.begin() + 1, actions.end() - 1);
  // The state under the cell's leads to the nested choice or away from it.
  Hand beneath(7);
  beneath.packed = p;
  beneath.cfg.productions = cfg.productions;
  auto& under = beneath.packed;
  under.states.resize(11);
  under.states[9].actions = under.states[10].actions = {{2, shift, 0}};
  under.states[0].actions[0].frames = 1;
  under.gotos[0] = {{9, 1}, {10, 8}};
  under.gotos[1] = {{1, 4}};
  const auto choice = decision_of(beneath.predict(0, 10), 10);
  CHECK(choice.depth == 1 &&
        plan_over(choice, 9).kind == cursiv::engine::kPlanLook &&
        plan_over(choice, 10) == PrefixPlan{1, cursiv::engine::kPlanArm});
  CHECK(!open_arm(predict()));
  p.states[1].actions.push_back({1, reread, 0});
  CHECK(open_arm(predict()) == 0u);
  p.states[1].actions.pop_back();
  p.gotos[1][0].target = 1;
  CHECK(open_arm(predict()) == 0u);
  p.gotos[1][0].target = 4;
  p.modeTerminals.push_back(p.modeTerminals.front());
  p.modeTies.resize(p.modeCount());
  p.states[5].mode = 1;
  p.states[3].actions = p.states[2].actions;
  p.gotos[2].push_back({3, 7});
  const auto apart = predict();
  CHECK(apart.looks.size() == 1);
  const auto& modes = apart.looks.front().arms;
  CHECK(modes.size() == 3 && modes[0].mode == 0 && modes[1].mode == 0 &&
        modes[2].mode == 1);
  CHECK(shift_of(apart, modes[0], 2) == 2 &&
        shift_of(apart, modes[1], 2) == 2 && shift_of(apart, modes[2], 3) == 2);
  // One mode can nominate a token another mode must defer.
  p.states[2].actions = p.states[3].actions =
      p.states[5].actions = {{2, shift, 8}};
  const auto local = predict();
  CHECK(decision_of(local, 10).fallback.kind == cursiv::engine::kPlanLook);
  cfg.productions[1].rhs = {1, 1, 1};
  lr.resize(p.states.size());
  lr[4].named = {1};
  CHECK(open_arm(predict()) == 0u);

  std::ranges::reverse(actions);
  CHECK(open_arm(predict()) == 1u);
  lr[1].named = {1};
  CHECK(open_arm(predict()) == 1u);
  p.states[3].reduce = static_cast<std::uint32_t>(cfg.productions.size());
  cfg.productions.emplace_back().start = true;
  CHECK(predict().cells.empty());
}

void a_look_steps_past_the_tokens_its_arms_share() {
  Hand hand(5);
  auto& [cfg, p, lr, before] = hand;
  p.states.resize(10);
  p.gotos.resize(3);
  using enum PackedAction::Kind;
  using Steps = PrefixPredictions::Steps;
  p.states[0].actions = {{1, shift, 1}, {1, shift, 2}};
  p.states[1].actions = {{2, shift, 3}, {3, shift, 4}};
  p.states[2].actions = {{3, shift, 5}, {4, shift, 3}};
  for (unsigned arm : {1u, 2u}) {
    p.states[3 + arm].reduce =
        static_cast<std::uint32_t>(cfg.productions.size());
    p.states[3 + arm].height = 2;
    auto& run = cfg.productions.emplace_back();
    run.lhs = arm;
    run.rhs = {nonterminal(arm), 3};
    p.gotos[arm].push_back({0, arm});
  }
  const auto predict = [&] { return hand.predict(0, 8); };
  // A list both arms read leads back to the same look, conditions or not.
  const auto loop = predict();
  CHECK(loop.looks.size() == 1 && loop.looks[0].steps == Steps{{3, 0}});
  cfg.productions.back().tests.emplace_back().ahead = {1};
  CHECK(predict().looks.front().steps == loop.looks.front().steps);

  // The token after the shared one tells the arms, until it is shared too.
  p.states[4].reduce = p.states[5].reduce = kNone;
  p.states[4].actions = {{2, shift, 3}};
  p.states[5].actions = {{4, shift, 3}};
  p.states[1].actions.erase(p.states[1].actions.begin());
  p.states[2].actions.pop_back();
  const auto later = predict();
  CHECK(later.looks.size() == 2 && later.looks[0].steps == Steps{{3, 1}} &&
        later.looks[1].steps.empty());
  // Another cell whose stacks read alike shares its looks.
  p.states[6] = p.states[0];
  p.states[6].actions[0].value = 7;
  p.states[7] = p.states[1];
  auto shared = predict();
  prefix_predictions(shared, cfg, p, 6, 9, p.states[6].actions);
  CHECK(shared.looks.size() == 4 && shared.ways.size() == 2);
  shared.share();
  CHECK(shared.looks.size() == 2 && shared.ways.size() == 1 &&
        shared.cells.at(8) == shared.cells.at(9));
  p.states[5].actions = p.states[4].actions;
  CHECK(predict().cells.empty());
}

}  // namespace

int main() {
  a_doubted_condition_refuses_no_token();
  an_arm_of_tied_terminals_names_the_one_it_takes();
  a_refused_arm_leaves_the_split();
  a_shared_reader_needs_a_terminal_that_separates_its_arms();
  indentation_depends_on_the_shift_and_the_next_reader();
  a_uniform_goto_can_predict_below_the_known_stack();
  a_prediction_reads_each_state_its_reductions_uncover();
  nested_choices_keep_their_outer_arm();
  a_look_steps_past_the_tokens_its_arms_share();
  return cursiv::test::report("Prefixes_test");
}
