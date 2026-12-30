#include "cursiv/engine/parser/Split.hpp"

#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "cursiv/Check.hpp"
#include "cursiv/engine/parser/Explorer.hpp"
#include "cursiv/engine/parser/Machine.hpp"
#include "cursiv/engine/parser/Parse.hpp"
#include "cursiv/engine/parser/Tables.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "support/HandTables.hpp"

namespace {

using namespace cursiv;
using namespace cursiv::engine;
using support::hand::Lexer;
using support::hand::Reading;

// The reading reduces nothing to a symbol that leads to state `state`.
void makes(Explorer& x, std::uint32_t state, Token held = {nullptr, 0}) {
  x.here();
  x.push(state, 0, held);
}

void a_forced_reread_stops_at_the_next_grammar_choice() {
  Lexer lexer;
  lexer.tables.explore = [](Explorer& x) {
    return x.resume == 3 ? split_on(x, x.tok, {4, 2}) : refused(x, x.tok);
  };
  Reading input(lexer.tables, "a", cursiv::kNoCancel);
  auto& m = input.machine;
  split_on(m, token(0, m.end, 1), {2, 2, 1});
  CHECK(arm(m) == 3 && m.plan.size() == 1);
}

void joined_readings_retain_only_a_previous_survivor() {
  Lexer lexer;
  lexer.tables.explore = [](Explorer& x) {
    if (x.at == x.text.end) return Exit::joined;
    // The longer reading waits for the shorter one to catch up.
    const auto* end = x.resume == 3 ? x.at + 1 : x.text.end;
    x.shift(x.resume, 0, token(x.read(), end, 1));
    return x.shifted();
  };
  for (const std::string_view text : {"", "a", "ab"}) {
    Reading input(lexer.tables, text, cursiv::kNoCancel);
    auto& m = input.machine;
    split_on(m, token(0, m.end, 1), {2, 2});
    CHECK(arm(m) == (text.empty() ? kNoStack : 2u));
  }
}

void a_lexical_fallback_cannot_elect_its_own_cycle() {
  Lexer lexer;
  lexer.tables.explore = [](Explorer& x) {
    return x.resume == 2 ? refused(x, x.tok) : split_on(x, x.tok, {2, 2, 1});
  };
  Reading input(lexer.tables, "a", cursiv::kNoCancel);
  auto& m = input.machine;
  split_on(m, token(0, m.end, 1), {2, 2, 1});
  CHECK(arm(m) == kNoStack);
}

void a_split_keeps_the_bytes_consumed_by_a_repair() {
  Lexer lexer;
  Reading reading(lexer.tables, "abc", cursiv::kNoCancel);
  auto& m = reading.machine;
  m.at = m.src + 2;
  m.hide(0, m.at, kSkippedElement);
  CHECK(split_on(m, token(2, m.end, 1), {4, 2}) == Exit::split);
  CHECK(m.at == m.src + 2);
}

void refused_readings_keep_the_preferred_derivation() {
  Lexer lexer;
  constexpr std::uint32_t at[]{0, 0, 0}, order[]{0, 16};
  lexer.tables.symbolAt = at;
  lexer.tables.productionOrder = order;
  lexer.tables.explore = [](Explorer& x) {
    x.push(1, x.resume - 2, x.tok);
    return refused(x, x.tok);
  };
  Reading reading(lexer.tables, "a", cursiv::kNoCancel);
  auto& m = reading.machine;
  split_on(m, token(0, m.end, 1), {2, 2});
  CHECK(arm(m) == 2);
}

// A refused reading keeps the split it took after its last node, also where
// the other arm makes that node too.
void a_refused_reading_keeps_the_split_past_its_last_node() {
  static bool forest;
  Lexer lexer;
  constexpr std::uint32_t at[]{0, 0, 0}, order[]{0, 16};
  lexer.tables.symbolAt = at;
  lexer.tables.productionOrder = order;
  lexer.tables.explore = [](Explorer& x) {
    if (x.resume == 2) {
      x.push(1, 0, x.tok);
      return split_on(x, x.tok, {4, 2});
    }
    if (x.resume == 3 && forest) x.push(1, 1, x.tok);
    return x.resume == 4 ? refused(x, x.tok) : Exit::joined;
  };
  for (const bool made : {false, true}) {
    forest = made;
    Reading reading(lexer.tables, "a", cursiv::kNoCancel);
    auto& m = reading.machine;
    split_on(m, token(0, m.end, 1), {2, 2});
    CHECK(arm(m) == 2);
    CHECK((m.plan == std::vector<std::uint32_t>{2, 4}));
  }
}

void a_fully_refused_split_keeps_its_furthest_plan_without_replaying() {
  Lexer lexer;
  lexer.tables.explore = [](Explorer& x) {
    const auto i = static_cast<TextOffset>(x.at - x.text.src);
    if (x.at == x.text.end) return refused(x, token(i, x.at, kEndOfInput));
    x.shift(x.resume == 2 || x.resume == 8 ? 4 : 5, 0, token(i, x.at + 1, 1));
    return x.shifted();
  };
  for (const std::string_view text : {"aa", "aaa"}) {
    Reading input(lexer.tables, text, cursiv::kNoCancel);
    auto& m = input.machine;
    split_on(m, token(0, m.src + 1, 1), {2, 2});
    resolve(m, {m.frames, m.top}, {}, m.at, m.tok, m.indented, m.arms, m.plan,
            4);
    CHECK(m.explored == 4 && m.plan.empty() && !follow_furthest(m));
    CHECK(arm(m) == kNoStack);
    const auto explored = m.explored;
    CHECK(follow_furthest(m) == (text.size() >= kValidateShifts));
    CHECK(m.explored == explored);
    if (text.size() >= kValidateShifts)
      CHECK(m.plan.size() == 1 && m.plan.front() == 2);
  }
}

void consecutive_splits_survive_a_forest_election() {
  Lexer lexer;
  constexpr std::uint32_t at[]{0, 0, 0, 0}, order[]{0, 16, 32};
  lexer.tables.symbolAt = at;
  lexer.tables.productionOrder = order;
  lexer.tables.explore = [](Explorer& x) {
    if (x.resume == 2) return split_on(x, x.tok, {4, 3});
    if (x.resume == 5) return split_on(x, x.tok, {7, 3});
    if (x.resume == 4 || x.resume == 7 || x.resume == 8)
      return refused(x, x.tok);
    x.push(1, x.resume == 9 ? 0 : x.resume == 6 ? 1 : 2, x.tok);
    return Exit::accepted;
  };
  Reading input(lexer.tables, "a", cursiv::kNoCancel);
  auto& m = input.machine;
  split_on(m, token(0, m.end, 1), {2, 2});
  CHECK(arm(m) == 2);
  CHECK((m.plan == std::vector<std::uint32_t>{2, 5, 9}));
  const auto explored = m.explored;
  Machine::Checkpoint saved;
  m.checkpoint(saved);
  CHECK((saved.plan == std::vector<std::uint32_t>{5, 9}));
  for (int pass = 0; pass < 2; ++pass) {
    if (pass) m.rewind(saved);
    split_on(m, m.tok, {4, 3});
    CHECK(arm(m) == 5);
    split_on(m, m.tok, {7, 3});
    CHECK(arm(m) == 9 && m.explored == explored);
  }
  m.checkpoint(saved);
  CHECK(saved.plan.empty());
}

void a_fold_continues_past_its_shared_base_in_either_arm() {
  Lexer lexer;
  constexpr std::uint32_t at[]{0, 1, 1, 2}, order[]{19, 2, 0};
  lexer.tables.symbolAt = at;
  lexer.tables.productionOrder = order;
  lexer.tables.explore = [](Explorer& x) {
    x.node = x.stacks.push(1, x.node, {}, 0, 0, {.production = 1}).node;
    x.pop(1);
    if (x.resume == x.tok.terminal()) {
      x.push(2, 0, x.tok);
      x.pop(1);
    }
    x.push(3, 2, x.tok);
    return Exit::accepted;
  };
  for (std::uint16_t turn : {1, 2}) {
    Reading input(lexer.tables, "a", cursiv::kNoCancel);
    auto& m = input.machine;
    split_on(m, token(0, m.end, turn), {1, 2});
    CHECK(arm(m) == turn);
  }
}

void an_election_compares_each_ambiguous_child_before_the_last_decides() {
  Lexer lexer;
  constexpr unsigned width = 256;
  constexpr std::uint32_t at[]{0, width, width, width, width},
      order[]{0, 16, 32, 48};
  lexer.tables.symbolAt = at;
  lexer.tables.productionOrder = order;
  lexer.tables.explore = [](Explorer& x) {
    for (unsigned i = 0; i < width; ++i) {
      const auto parent = x.node;
      const auto preferred = i + 1 == width && x.resume == 3 ? 2u : 1u;
      x.stacks.push(x.resume, parent, {i}, 0, 0, {.production = preferred});
      x.node =
          x.stacks.push(x.resume, parent, {i}, 0, 0, {.production = 3}).node;
    }
    x.pop(width);
    x.push(1, 0, x.tok);
    return Exit::accepted;
  };
  Reading reading(lexer.tables, "a", cursiv::kNoCancel);
  auto& m = reading.machine;
  split_on(m, token(0, m.end, 1), {2, 2});
  CHECK(arm(m) == 2);
}

void lexical_probes_charge_their_actions_and_keep_all_fallbacks() {
  Lexer lexer;
  lexer.tables.explore = [](Explorer& x) {
    if (x.resume == 2) return split_on(x, x.tok, {10, 2});
    if (x.resume == 10) return refused(x, x.tok);
    CHECK(x.resume == 11);
    x.shift(1, 0, x.tok);
    return x.shifted();
  };
  Reading input(lexer.tables, "a", cursiv::kNoCancel);
  auto& m = input.machine;
  split_on(m, token(0, m.end, 1), {2, 4, 3});
  CHECK(m.arms.rereads == 3);
  resolve(m, {m.frames, m.top}, {}, m.at, m.tok, m.indented, m.arms, m.plan);
  CHECK(m.explored == 4 && m.plan.size() == 1 && m.plan.front() == 2);
}

// The tables of a prediction whose first way takes the first look: a byte of
// shifts per row.
PrefixTable looking(const std::uint8_t* shifts, const PrefixArm* arms,
                    const PrefixLook* looks, const PrefixStep* steps) {
  static constexpr PrefixWay way{0, {0, kPlanLook}, 0, 0};
  return {&way, nullptr, nullptr, shifts, 1, arms, looks, steps};
}

void prefix_predictions_require_a_unique_shift() {
  Lexer lexer;
  Reading input(lexer.tables, "a", cursiv::kNoCancel);
  auto& m = input.machine;
  split_on(m, token(0, m.end, 1), {2, 2});
  static unsigned reads;
  const Reader read = [](Machine& m, const char*, std::uint32_t) {
    ++reads;
    return m.tok;
  };
  lexer.modes[1].read = read;
  static constexpr std::uint8_t rows[]{0, 1 << 2, 2 << 2};
  constexpr std::uint16_t absent = 0, unknown = 1, shifts = 2;
  PrefixArm arms[]{{unknown, 1, 0}, {absent, kSameMode, 1}};
  const PrefixLook pair{0, 0, 2, 0};
  const auto predict = [&] {
    return predict_arm(m, looking(rows, arms, &pair, nullptr), 1);
  };
  CHECK(predict().arm == kNoStack);
  arms[0].shifts = absent;
  CHECK(predict().arm == kNoStack);
  arms[1].shifts = shifts;
  reads = 0;
  CHECK(predict().arm == 3 && reads == 1);
  static constexpr PrefixWay nested{0, {0, kPlanLook}, 0, 0};
  static constexpr PrefixLook three{0, 0, 3, 0};
  static PrefixArm leaves[]{
      {absent, 1, 0}, {absent, kSameMode, 1}, {shifts, kSameMode, 0}};
  static constexpr PrefixTable fork{&nested, nullptr, nullptr, rows,
                                    1,       leaves,  &three,  nullptr};
  reads = 0;
  CHECK(predict_arm(m, fork, 1).arm == 2 && reads == 1);
  leaves[0].shifts = shifts;
  CHECK(predict_arm(m, fork, 1).arm == 2);
  leaves[1].shifts = shifts;
  CHECK(predict_arm(m, fork, 1).arm == kNoStack);

  // An arm of tied terminals stands where its own reads the held token.
  const TerminalForm forms[3];
  lexer.tables.forms = forms;
  arms[0].shifts = shifts;
  CHECK(predict().arm == kNoStack);
  arms[0].terminal = 2;
  arms[1].terminal = 1;
  CHECK(predict().arm == 3);
  std::swap(arms[0].terminal, arms[1].terminal);
  CHECK(predict().arm == 2);

  // A way leads to the next while the stack holds the state it asks for.
  static constexpr PrefixWay chain[]{{0, {1, kPlanWay}, 0, 0},
                                     {0, {1, kPlanArm}, 0, 0},
                                     {0, {1, kPlanArm}, 9, 0}};
  static constexpr PrefixTable chained{chain, nullptr, nullptr, nullptr,
                                       1,     nullptr, nullptr, nullptr};
  CHECK(predict_arm(m, chained, 1).arm == 3);
  static constexpr PrefixTable shallow{chain + 2, nullptr, nullptr, nullptr,
                                       1,         nullptr, nullptr, nullptr};
  CHECK(predict_arm(m, shallow, 1).arm == kNoStack);

  // Where the reader of one arm lexes nothing, the arm that takes any token
  // stands.
  static constexpr std::uint8_t either[]{0b00101000, 0b10101010};
  static constexpr PrefixArm unread[]{{0, 1, 0}, {1, kSameMode, 1}};
  const auto miss = [&] {
    return predict_arm(m, looking(either, unread, &pair, nullptr), 1);
  };
  CHECK(miss().arm == kNoStack);
  lexer.modes[1].read = [](Machine& m, const char* p, std::uint32_t) {
    return token(p - m.src, p, m.t.terminalCount);
  };
  CHECK(miss().arm == 3);

  Reading longer(lexer.tables, "abc", cursiv::kNoCancel);
  auto& many = longer.machine;
  split_on(many, token(0, many.end, 1), {7, 3});
  lexer.modes[1].read = [](Machine& m, const char*, std::uint32_t) {
    return token(0, m.src + 1, 1);
  };
  lexer.modes[2].read = [](Machine& m, const char*, std::uint32_t) {
    return token(0, m.end, 1);
  };
  // Arms that each shift the token they read leave the text to tell, the
  // longer token as the shorter.
  PrefixArm rivals[]{{shifts, 1, 0}, {absent, kSameMode, 2}, {shifts, 2, 1}};
  const PrefixLook rival{0, 0, 3, 0};
  const auto choose = [&] {
    return predict_arm(many, looking(rows, rivals, &rival, nullptr), 1);
  };
  CHECK(choose().arm == kNoStack);
  rivals[0].shifts = absent;
  CHECK(choose().arm == 8);
  rivals[0].shifts = shifts;
  rivals[2].shifts = absent;
  CHECK(choose().arm == 7);
  // Nor is a token one arm reads two ways the one the arms share.
  static constexpr PrefixArm twice[]{
      {shifts, 2, 0}, {shifts, 1, 0}, {shifts, kSameMode, 1}};
  static constexpr PrefixLook looks[]{{0, 0, 3, 1}, {0, 0, 2, 0}};
  static constexpr PrefixStep steps[]{{1, 1}};
  CHECK(predict_arm(many, looking(rows, twice, looks, steps), 1).arm ==
        kNoStack);
}

void a_look_reads_on_while_its_arms_share_the_token() {
  Lexer lexer;
  const Reader read = [](Machine& m, const char* p, std::uint32_t mode) {
    const auto at = static_cast<TextOffset>(p - m.src);
    if (p == m.end) return token(at, p, kEndOfInput);
    return token(at, p + (*p == '=' ? mode : 1),
                 *p == 'e'   ? 2
                 : *p == 'l' ? 3
                             : 1);
  };
  lexer.modes[1].read = lexer.modes[2].read = read;
  // The first arm reads `e` after the shared tokens, the second `l`.
  static constexpr std::uint8_t shifts[]{0b00101000, 0b10001000};
  PrefixArm arms[]{{0, 1, 0}, {1, kSameMode, 1}};
  const PrefixLook looks[]{{0, 0, 2, 1}};
  const PrefixStep steps[]{{1, 0}};
  const auto arm = [&](std::string_view text) {
    Reading input(lexer.tables, text, cursiv::kNoCancel);
    auto& m = input.machine;
    split_on(m, token(0, m.src + 1, 1), {2, 2});
    return predict_arm(m, looking(shifts, arms, looks, steps), 1).arm;
  };
  CHECK(arm("axxxe;") == 2);
  CHECK(arm("axxxl;") == 3);
  CHECK(arm("ae") == 2);
  CHECK(arm("axxx") == kNoStack);
  // Readers of two modes go on only past a token they read alike.
  arms[1].mode = 2;
  CHECK(arm("axxl") == 3);
  CHECK(arm("ax==l") == kNoStack);
}

void a_typed_reread_returns_the_longest_eligible_shift() {
  Lexer lexer;
  lexer.tables.explore = [](Explorer& x) {
    if (x.resume == 4) return split_on(x, x.tok, {7, 2, 1});
    if (x.resume == 7) return refused(x, x.tok);
    const auto length = x.resume % 2 + 1;
    x.shift(1, 0, token(0, x.text.src + length, 1));
    return x.shifted();
  };
  Reading input(lexer.tables, "aa", cursiv::kNoCancel);
  auto& m = input.machine;
  Cactus stacks;
  stacks.clear({m.frames, m.top});
  const cursiv::engine::Reading from{0, 0, m.src, token(0, m.src + 1, 2)};
  for (unsigned first : {2u, 3u, 4u}) {
    Token shifted{};
    CHECK(takes(m, stacks, from, first, 2, 1, &shifted));
    CHECK(shifted.terminal() == 1 && shifted.end == m.end);
  }
}

void a_prediction_expires_after_its_last_reader() {
  static unsigned begun;
  Lexer lexer;
  lexer.modes[1].read = [](Machine& m, const char*, std::uint32_t) {
    return token(1, m.src + 2, 1);
  };
  lexer.modes[2].read = [](Machine& m, const char*, std::uint32_t) {
    return token(1, m.src + 4, 2);
  };
  lexer.tables.drive = [](Machine& m) {
    begun += m.resume == 0;
    if (m.resume == 0 && *m.src != '?')
      return split_on(m, token(0, m.src + 1, 1), {2, 2});
    for (TextOffset i = 0; m.src + i != m.end; ++i) m.tape.leaf(i, i + 1, 1);
    return *m.src == 'a' ? Exit::accepted : refused(m, m.tok);
  };
  lexer.tables.explore = [](Explorer& x) { return refused(x, x.tok); };
  lexer.tables.predict = [](Machine& m) {
    constexpr PrefixArm arms[]{{0, 2, 0}, {0, 1, 1}};
    constexpr std::uint8_t shifts[]{2 << 2};
    constexpr PrefixLook look{0, 0, 2, 0};
    return predict_arm(m, looking(shifts, arms, &look, nullptr), 1);
  };
  for (const std::string_view text :
       {"aaaa", "?aaa", "baaa", "baaaa", "baaaaa", "baaaaaa"}) {
    Reading input(lexer.tables, text, cursiv::kNoCancel);
    reserve_for(input.machine.tape, text.size());
    begun = 0;
    CHECK(run(input.machine, true) ==
          (text.front() == 'a' ? Exit::accepted : Exit::refused));
    CHECK((begun == 2) ==
          (text.front() == 'b' && text.size() < 4 + kValidateShifts));
  }
}

// A split whose first arm is refused at once, and whose second reads the first
// token.
Exit parts(Explorer& x) {
  if (x.resume == 2 || x.at != x.text.src) return refused(x, x.tok);
  x.shift(1, 0, x.tok);
  return x.shifted();
}

void the_last_reading_left_is_taken_unread() {
  Lexer lexer;
  lexer.tables.explore = parts;
  lexer.tables.drive = [](Machine& m) {
    return m.resume == 0   ? split_on(m, token(0, m.src + 1, 1), {2, 2})
           : m.resume == 3 ? Exit::accepted
                           : refused(m, m.tok);
  };
  Reading input(lexer.tables, "ab", cursiv::kNoCancel);
  CHECK(run(input.machine, true) == Exit::accepted);
  CHECK(input.machine.explored == 1);
}

// Refused right after a reading taken unread, the text is read once more, with
// each reading followed to its end.
void a_text_refused_behind_an_unread_reading_is_read_again() {
  static std::vector<std::uint32_t> resumed;
  Lexer lexer;
  lexer.tables.explore = parts;
  lexer.tables.drive = [](Machine& m) {
    resumed.push_back(m.resume);
    return m.resume == 0 ? split_on(m, token(0, m.src + 1, 1), {2, 2})
                         : refused(m, m.tok);
  };
  Reading input(lexer.tables, "ab", cursiv::kNoCancel);
  CHECK(run(input.machine, true) == Exit::refused);
  CHECK((resumed == std::vector<std::uint32_t>{0, 3, 0}));
}

void a_fallback_is_taken_where_no_other_arm_reads_the_token() {
  static bool takes;
  Lexer lexer;
  lexer.tables.drive = [](Machine& m) {
    if (m.resume == 0) return split_on(m, token(0, m.src + 1, 1), {2, 2, 1});
    if (m.resume == 3) return Exit::accepted;
    if (takes) ++m.at;
    return refused(m, m.tok);
  };
  lexer.tables.explore = [](Explorer& x) {
    if (x.resume == 3) return Exit::accepted;
    if (!takes) return refused(x, x.tok);
    if (x.at != x.text.src) return refused(x, x.tok);
    x.shift(1, 0, x.tok);
    return x.shifted();
  };
  for (const bool ordinary : {false, true}) {
    takes = ordinary;
    Reading input(lexer.tables, "ab", cursiv::kNoCancel);
    CHECK(run(input.machine, true) ==
          (ordinary ? Exit::refused : Exit::accepted));
  }
}

void the_reader_checks_its_stop_only_at_a_split() {
  Lexer lexer;
  lexer.tables.drive = [](Machine& m) {
    ++m.explored;
    if (m.at == m.end) return Exit::accepted;
    if (*m.at == '?') return refused(m, m.tok);
    return split_on(m, token(0, m.end, 1), {2, 2});
  };
  for (auto [text, expected] : {std::pair{"", Exit::accepted},
                                {"?", Exit::refused},
                                {"a", Exit::split}}) {
    Reading input(lexer.tables, text, cursiv::kNoCancel);
    unsigned stops = 0;
    CHECK(run(input.machine, false, [&] {
            ++stops;
            return true;
          }) == expected);
    CHECK(input.machine.explored == 1);
    CHECK(stops == (expected == Exit::split));
  }
}

void a_predicate_can_read_the_whole_suffix() {
  Lexer lexer;
  const std::uint16_t mode[]{kNoToken};
  lexer.tables.stateMode = mode;
  lexer.tables.explore = [](Explorer& x) {
    if (x.at == x.text.end) return Exit::accepted;
    x.taken = token(static_cast<TextOffset>(x.at - x.text.src), x.at + 1, 1);
    ++x.at;
    return Exit::shifted;
  };
  const std::string text(1'050'000, 'a');
  Reading reading(lexer.tables, text, cursiv::kNoCancel);
  auto& m = reading.machine;
  CHECK(m.reads(0, m.src, token(0, m.src + 1, 1), {}));
}

void nested_predicates_settle_each_request_before_retrying_the_step() {
  Lexer lexer;
  const std::uint16_t modes[]{kNoToken, kNoToken};
  lexer.tables.stateMode = modes;
  lexer.tables.explore = [](Explorer& x) {
    if (x.under() == 1) return Exit::accepted;
    if (x.text.observe_end(x.at == x.text.end))
      return x.text.ended == kEndOfInput ? Exit::accepted : Exit::refused;
    const char* next = x.at + 1;
    const Token look = token(static_cast<TextOffset>(next - x.text.src),
                             next == x.text.end ? next : next + 1,
                             next == x.text.end ? x.text.ended : 1);
    const bool rest = x.text.reads(0, next, look, {});
    const bool sibling = x.text.reads(1, x.at, x.tok, {});
    return rest && sibling ? Exit::accepted : Exit::refused;
  };
  const std::string text(4096, 'a');
  Reading input(lexer.tables, text, cursiv::kNoCancel);
  auto& m = input.machine;
  const Token first = token(0, m.src + 1, 1);
  for (const bool whole : {false, true}) {
    m.read_to(m.src + (whole ? text.size() : text.size() / 2),
              whole ? kEndOfInput : lexer.tables.terminalCount);
    for (unsigned attempt = 0; attempt < 2; ++attempt) {
      const auto explored = m.explored;
      const auto result =
          m.on_text([&] { return m.reads(0, m.src, first, {}); });
      CHECK(result.value == whole && result.atCut);
      if (attempt != 0) CHECK(m.explored == explored);
    }
  }
}

void a_predicate_leaves_a_cyclic_reread_and_tries_its_sibling() {
  Lexer lexer;
  const std::uint16_t mode[]{kNoToken};
  lexer.tables.stateMode = mode;
  lexer.tables.explore = [](Explorer& x) {
    if (x.resume == 2) return Exit::refused;
    if (x.resume == 3) return Exit::accepted;
    x.arms = {2, 3, 2};
    return Exit::split;
  };
  Reading reading(lexer.tables, "a", cursiv::kNoCancel);
  auto& m = reading.machine;
  CHECK(m.reads(0, m.src, token(0, m.end, 1), {}));
}

void a_reread_keeps_the_parent_that_reached_the_split() {
  Lexer lexer;
  lexer.tables.explore = [](Explorer& x) {
    if (x.resume == 4) return refused(x, x.tok);
    if (x.resume == 5) {
      x.pop(1);
      CHECK(x.under() == 2);
      return Exit::joined;
    }
    if (x.resume == 3) makes(x, 2);
    makes(x, 1, x.tok);
    if (x.resume == 2) {
      x.pop(1);
      return Exit::joined;
    }
    CHECK(!x.parted(nullptr, x.at, 0, nullptr, 0));
    return split_on(x, x.tok, {4, 2, 1});
  };
  const std::array<Frame, 1> frames{};
  CstRun tape;
  Machine text(lexer.tables, "a", tape, kNoCancel);
  resolve(text, frames, {}, text.src, token(0, text.end, 1), {}, {2, 2},
          text.plan);
  CHECK(text.explored == 8);
}

}  // namespace

int main() {
  a_forced_reread_stops_at_the_next_grammar_choice();
  joined_readings_retain_only_a_previous_survivor();
  a_lexical_fallback_cannot_elect_its_own_cycle();
  a_split_keeps_the_bytes_consumed_by_a_repair();
  refused_readings_keep_the_preferred_derivation();
  a_refused_reading_keeps_the_split_past_its_last_node();
  a_fully_refused_split_keeps_its_furthest_plan_without_replaying();
  consecutive_splits_survive_a_forest_election();
  a_fold_continues_past_its_shared_base_in_either_arm();
  an_election_compares_each_ambiguous_child_before_the_last_decides();
  lexical_probes_charge_their_actions_and_keep_all_fallbacks();
  prefix_predictions_require_a_unique_shift();
  a_look_reads_on_while_its_arms_share_the_token();
  a_typed_reread_returns_the_longest_eligible_shift();
  a_prediction_expires_after_its_last_reader();
  a_fallback_is_taken_where_no_other_arm_reads_the_token();
  the_last_reading_left_is_taken_unread();
  a_text_refused_behind_an_unread_reading_is_read_again();
  the_reader_checks_its_stop_only_at_a_split();
  a_predicate_can_read_the_whole_suffix();
  nested_predicates_settle_each_request_before_retrying_the_step();
  a_predicate_leaves_a_cyclic_reread_and_tries_its_sibling();
  a_reread_keeps_the_parent_that_reached_the_split();
  return cursiv::test::report("Split_test");
}
