#include "cursiv/engine/recovery/Unclosed.hpp"

#include <array>
#include <cstdint>
#include <string>
#include <string_view>

#include "cursiv/Check.hpp"
#include "cursiv/engine/parser/Machine.hpp"
#include "cursiv/engine/parser/Tables.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "support/HandTables.hpp"

namespace {

using namespace cursiv;
using namespace cursiv::engine;
using support::hand::Lexer;
using support::hand::Matcher;
using support::hand::Reading;
using support::hand::scanned;

void a_resumed_token_keeps_its_longest_ending() {
  Lexer lexer;
  std::array<std::uint8_t, 256> openers{};
  openers['a'] = 1;
  const std::uint8_t bodies[] = {0, 0, 1, 0, 0};
  const std::uint16_t initial = 0;
  const LexResolution shorter{.token = 2, .back = 2};
  lexer.states[2].accept = 0;
  lexer.states[3].accept = 1;
  lexer.win[2] = kWinResolved;
  lexer.tables.lexOpeners = openers.data();
  lexer.tables.lexBodies = bodies;
  lexer.tables.followOf = lexer.tables.stateMode = &initial;
  lexer.tables.resolutions = &shorter;
  Reading input(lexer.tables, "a? !", cursiv::kNoCancel);
  LexWork work{100};
  LexVisits visits;
  const auto token = unclosed(ModeLexer(input.machine, 0), 0, work, visits);
  CHECK(token.closed && token.terminal == 1 && token.open == 1 &&
        token.end == 3);
}

void repeated_lexical_leads_match_a_token_once() {
  Lexer lexer;
  const Matcher matcher({{.ends = {{0, 0, LexTest::none}}}},
                        {{.action = MatchAction::scan, .ends = true}},
                        [](std::string_view text) {
                          ++scanned;
                          return text.size();
                        });
  lexer.tables.match = &matcher.tables;
  std::array<std::uint8_t, 256> openers{};
  openers['a'] = 1;
  const std::uint8_t bodies[5]{};
  const std::uint16_t initial = 0;
  const LexResolution resolution{
      .token = 1, .otherwise = kWinNone, .test = LexTest::match};
  lexer.tables.lexOpeners = openers.data();
  lexer.tables.lexBodies = bodies;
  lexer.tables.followOf = lexer.tables.stateMode = &initial;
  lexer.tables.resolutions = &resolution;
  lexer.states[3].accept = lexer.states[2].accept;
  lexer.win[1] = kWinResolved;
  const std::string source(32, 'a');
  Reading input(lexer.tables, source, cursiv::kNoCancel);
  LexWork work{3 * source.size()};
  LexVisits visits;
  scanned = 0;
  const auto token = unclosed(ModeLexer(input.machine, 0), 0, work, visits);
  CHECK(token.terminal == kNoToken && !work.cut);
  CHECK(scanned == 1);

  // With only the first lead, the scanner still decides the entire span.
  const std::uint64_t reachable = 1u << 1;
  lexer.tables.terminalSets = &reachable;
  lexer.onward[0] = 1u << 1;
  Machine& m = input.machine;
  // Terminal 1 reads alone in mode 0.
  static constexpr TiedTerminal tied[3]{};
  lexer.tables.tied = tied;
  constexpr std::uint16_t id[]{1};
  CHECK(m.reads_as({m.end, 2}, id));
  CHECK(!m.reads_as({m.end - 1, 2}, id));
  lexer.ranks[2] = 1;
  CHECK(!m.reads_as({m.end, 2}, id));
}

}  // namespace

int main() {
  a_resumed_token_keeps_its_longest_ending();
  repeated_lexical_leads_match_a_token_once();
  return cursiv::test::report("Unclosed_test");
}
