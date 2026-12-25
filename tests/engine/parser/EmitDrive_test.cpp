#include "cursiv/engine/parser/EmitDrive.hpp"

#include <algorithm>
#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "cursiv/Check.hpp"
#include "cursiv/engine/grammar/GrammarImage.hpp"
#include "cursiv/grammar/GrammarSpec.hpp"
#include "engine/ConformanceGrammars.hpp"
#include "support/Stages.hpp"

namespace {

using namespace cursiv::engine::gen;
using support::stages::Block;
using support::stages::emitted;
using support::stages::lowered;
using support::stages::plain_tables;
using support::stages::Postfix;
using support::stages::UnitChains;

// Eight words read in two places, and two readings of a name, decided at each
// token that may follow.
template <bool Longer>
struct SharedCells : cursiv::GrammarSpec {
  struct ID : terminal<some(cr<"a-z">)> {};
  struct Word : rule<lit<"1"> | lit<"2"> | lit<"3"> | lit<"4"> | lit<"5"> |
                     lit<"6"> | lit<"7"> | lit<"8">> {};
  struct Early : rule<create<Postfix>(ref<ID>)> {};
  struct Late : rule<create<Block>(ref<ID>)> {};
  static constexpr auto end() {
    if constexpr (Longer)
      return lit<")"> | lit<"]">;
    else
      return lit<")">;
  }
  struct Root : rule<(lit<"("> + ref<Word> + ref<Early> + lit<";">) |
                     (lit<"["> + ref<Word> + ref<Late> + lit<",">) |
                     (ref<Early> + end()) | (ref<Late> + end())> {};
  using entry = Root;
};

// The entries of the table `name` that the steps of `G` read.
template <class G>
std::vector<std::string> step_table(std::string_view name) {
  auto [image, cfg] = lowered<G>();
  const auto units = emitted(cfg, plain_tables(image, cfg));
  const std::string_view names = units.at("Table.hpp");
  const std::string_view values = units.at("Transitions.cpp");
  auto line = names.find("struct StepTables {");
  auto at = values.find("kSteps = {");
  while (true) {
    line = names.find('\n', line) + 1;
    at = values.find("\n{", at + 1);
    const auto field = names.substr(line, names.find('[', line) - line);
    if (field.ends_with(" " + std::string(name))) break;
  }
  std::vector<std::string> entries;
  for (const char c : values.substr(at, values.find('}', at) - at))
    if (c >= '0' && c <= '9')
      entries.back() += c;
    else if (entries.empty() || !entries.back().empty())
      entries.emplace_back();
  entries.pop_back();
  return entries;
}

// How many cells and how many checks of tied terminals `G` writes.
template <class G>
std::pair<std::string, std::size_t> cells_and_ties() {
  auto [image, cfg] = lowered<G>();
  const auto units = emitted(cfg, plain_tables(image, cfg));
  const std::string& table = units.at("ParserStates.hpp");
  const std::string& code = units.at("Transitions.cpp");
  const auto cells = table.find("cellCount = ");
  std::size_t ties = 0;
  for (auto at = code.find("TieCheck::"); at != code.npos;
       at = code.find("TieCheck::", at + 1))
    ++ties;
  return {table.substr(cells, table.find(';', cells) - cells), ties};
}

// A second split alike adds no cell and no arm.
void cells_and_arms_alike_are_written_once() {
  CHECK(cells_and_ties<SharedCells<false>>() ==
        cells_and_ties<SharedCells<true>>());
  const auto arms = step_table<SharedCells<false>>("arms");
  CHECK(arms.size() > 2 && arms == step_table<SharedCells<true>>("arms"));
}

struct SmallMatcherTie : cursiv::GrammarSpec {
  struct Nest : terminal<lit<"a"> + option(ref<Nest>) + lit<"z">> {};
  struct Any : terminal<some(cr<"a-e">) + !lit<"z">> {};
  struct Root : rule<ref<Nest> | ref<Any> | some(cr<"aA">) | some(cr<"bB">) |
                     some(cr<"cC">) | some(cr<"dD">) | some(cr<"eE">)> {};
  using entry = Root;
};

template <bool Twice>
struct TiedItems : SmallMatcherTie {
  struct Item : rule<(ref<Nest> | ref<Any>)+lit<".">> {};
  static constexpr auto items() {
    if constexpr (Twice)
      return (lit<"1"> + ref<Item> + lit<"3">) |
             (lit<"2"> + ref<Item> + lit<"3">);
    else
      return lit<"1"> + ref<Item> + lit<"3">;
  }
  struct Items : rule<items()> {};
  using entry = Items;
};

// Two states that hold the same tied terminals share their checks.
void ties_alike_are_written_once() {
  const std::size_t ties = cells_and_ties<TiedItems<false>>().second;
  CHECK(ties != 0 && ties == cells_and_ties<TiedItems<true>>().second);
}

void first_bytes_prune_small_matcher_ties() {
  auto [image, cfg] = lowered<SmallMatcherTie>();
  auto tables = plain_tables(image, cfg);
  const auto checks = [&] {
    return emitted(cfg, tables).at("Transitions.cpp");
  };
  const auto pruned = checks();
  // Only Nest needs the matcher. B through E have no matcher peer and
  // take their DFA cells directly. Any can meet all seven terminals.
  const auto has = [](const std::string& code, unsigned width) {
    return code.find("," + std::to_string(width) +
                     ",0,0,::cursiv::engine::TieCheck::grouped") !=
           std::string::npos;
  };
  CHECK(has(pruned, 5) && !has(pruned, 4) && has(pruned, 7));
  for (auto& starts : tables.firstClasses) starts.set(0);
  const auto shared = checks();
  CHECK(has(shared, 7) && !has(shared, 4) && !has(shared, 5));
}

struct WordPrefixes : cursiv::GrammarSpec {
  struct Blank : terminal<some(cr<"a-z">)> {};
  using ignored = Blank;
  struct Word : terminal<lit<"a"> + option(lit<"a">)> {};
  struct Root : rule<ref<Word>> {};
  using entry = Root;
};

std::size_t prefix_lexer_size(unsigned count) {
  auto [image, cfg] = lowered<WordPrefixes>();
  auto& word = *std::ranges::find(cfg.terminals, "Word", &Terminal::name);
  const auto start = image.nodes[word.body].first;
  std::vector<ImageId> parts(count, image.children[start + 1]);
  parts.front() = image.children[start];
  word.body = image.group(ImageKind::seq, parts);
  const auto tables = plain_tables(image, cfg);
  return emitted(cfg, tables).at("ParserStates.hpp").size();
}

void repeated_prefixes_add_code_linearly() {
  const auto small = prefix_lexer_size(64), medium = prefix_lexer_size(128);
  // Doubling the prefixes adds twice the code, allowing for wider state
  // numbers.
  CHECK(prefix_lexer_size(256) <= medium + 5 * (medium - small) / 2);
}

// The steps only some languages take that the units of `G` write: each is
// written where a cell names it.
template <class G>
std::string written_steps() {
  auto [image, cfg] = lowered<G>();
  const auto tables = plain_tables(image, cfg);
  const auto units = emitted(cfg, tables);
  std::string written;
  for (const std::string_view step :
       {"newline", "dedent_at_end", "tie", "split", "pass", "reread",
        "retry_tie", "tied_arm", "rival_arm"})
    if (std::ranges::any_of(units, [&](const auto& unit) {
          return unit.second.find("::template " + std::string(step) + "<M>") !=
                 std::string::npos;
        }))
      written += std::string(step) + " ";
  return written;
}

void only_the_steps_a_grammar_takes_are_written() {
  CHECK(written_steps<UnitChains>().empty());
  CHECK(written_steps<tconformance::KeywordTie>() == "tie tied_arm ");
  CHECK(written_steps<tconformance::AmbiguousList>() == "split ");
}

// A byte that begins no token gives the terminal past the last as a constant.
void the_lexer_writes_nothing_read_as_a_constant() {
  auto [image, cfg] = lowered<UnitChains>();
  const auto tables = plain_tables(image, cfg);
  const std::string lexer = emitted(cfg, tables).at("ParserStates.hpp");
  for (const auto* field : {"t.terminalCount", "t.runSets", "t.byteClass",
                            "t.wordBytes", "t.runScanners"})
    CHECK(lexer.find(field) == std::string::npos);
  CHECK(lexer.find("return token(begin, p, " +
                   std::to_string(tables.terminalElement.size()) + ");") !=
        std::string::npos);
}

}  // namespace

int main() {
  cells_and_arms_alike_are_written_once();
  ties_alike_are_written_once();
  first_bytes_prune_small_matcher_ties();
  repeated_prefixes_add_code_linearly();
  only_the_steps_a_grammar_takes_are_written();
  the_lexer_writes_nothing_read_as_a_constant();
  return cursiv::test::report("EmitDrive_test");
}
