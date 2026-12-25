// A grammar built to break error recovery. The repair of each corpus row is
// compared with the reference; the other checks are the diagnostics' cover of
// what was skipped, and a mutation pass.

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <random>
#include <source_location>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "cursiv/Check.hpp"
#include "cursiv/ParseHelper.hpp"
#include "cursiv/RecoveryLane.hpp"
#include "cursiv/parser/Parser.hpp"
#include "cursiv/syntax-tree/Cst.hpp"
#include "optionals/generated/OptionalsG/Module.hpp"
#include "torture/generated/Torture/Module.hpp"

namespace {

// Every span the elected parse skipped lies inside a diagnostic's span: a
// skipped token nobody reports is what an editor cannot work with.
void check_coverage(const cursiv::ParseResult& result,
                    const std::string& name) {
  const cursiv::Cst& cst = result.cst();
  for (cursiv::NodeId i = 0; i < cst.size(); ++i) {
    const cursiv::CstNode& n = cst[i];
    if (n.subtreeSize != 1 || !cursiv::test::detail::skipped_leaf(n) ||
        n.isHidden())
      continue;
    bool covered = false;
    for (const cursiv::ParseDiagnostic& d : result.diagnostics)
      if (d.isSyntax() && d.begin <= n.begin && n.end <= d.end) {
        covered = true;
        break;
      }
    if (!covered) {
      std::printf("  COVER %s: span [%u,%u) has no diagnostic\n", name.c_str(),
                  n.begin, n.end);
      ++cursiv::test::failures;
    }
  }
}

// The converse: a diagnostic that claims text (deleted, replaced, incomplete)
// covers only text the elected parse gave up, an error leaf or a region under
// a repaired reduce.
void check_claims(const cursiv::ParseResult& result, const std::string& name) {
  const cursiv::Cst& cst = result.cst();
  for (cursiv::NodeId i = 0; i < cst.size(); ++i) {
    const cursiv::CstNode& n = cst[i];
    if (n.subtreeSize != 1 || n.isHidden() || n.isRecovered()) continue;
    bool wrapped = false;
    for (cursiv::NodeId j = i + 1; j < cst.size() && !wrapped; ++j)
      if (cst[j].isRecovered() && cst[j].subtreeSize > 1 &&
          j - cst[j].subtreeSize + 1 <= i)
        wrapped = true;
    if (wrapped) continue;
    for (const cursiv::ParseDiagnostic& d : result.diagnostics) {
      if (d.kind == cursiv::DiagnosticKind::Inserted ||
          d.kind == cursiv::DiagnosticKind::ConversionError)
        continue;
      if (d.begin < n.end && n.begin < d.end) {
        std::printf("  CLAIM %s: diagnostic [%u,%u) covers live leaf [%u,%u)\n",
                    name.c_str(), d.begin, d.end, n.begin, n.end);
        ++cursiv::test::failures;
      }
    }
  }
}

namespace ct = cursiv::test;

// The row of a text beside those of the valid one, or of the text itself.
ct::RepairedText row(std::string& rows, const cursiv::Parser& engine,
                     const std::string& text, const std::string& name,
                     const ct::RepairedText* valid = nullptr) {
  const cursiv::ParseResult result = ct::expectValidTree(engine, text, name);
  ct::RepairedText read =
      ct::detail::repaired(engine.getGrammar(), result, text);
  rows += ct::detail::reference_row(name, read, valid ? *valid : read);
  check_coverage(result, name);
  check_claims(result, name);
  return read;
}

// Two one-byte deletions at random offsets, seeded so a failing pair
// reproduces without saving it.
void deleted_pairs_keep_a_tree(const cursiv::Parser& engine,
                               const std::string& seed) {
  std::mt19937 rng(0xC0FFEE);
  std::uniform_int_distribution<std::size_t> pick(0, seed.size() - 2);
  for (int i = 0; i < 2000; ++i) {
    const auto [b, a] = std::minmax({pick(rng), pick(rng)});
    if (a == b) continue;
    std::string doc = seed;
    doc.erase(a, 1);
    doc.erase(b, 1);
    ct::expectValidTree(engine, doc,
                        "del2@" + std::to_string(a) + "," + std::to_string(b));
  }
}

// `var X = ;` next to a well-formed `var Y = 2;`: the second declaration's
// tokens survive, and a parse that takes them to repair the first must lose
// the election.
void recycled_neighbour(std::string& rows) {
  const std::unique_ptr<cursiv::Parser> engine =
      topt::generated::OptionalsG::createParser();
  // With no anchor after Y, the freeze keeps the parse that saves it too.
  for (const auto& [text, name] :
       {std::pair{"recycle var X = ; var Y = 2;", "recycled_neighbour"},
        {"recycle var X = ; var Y = ;", "recycled_neighbour_twin"}}) {
    const auto read = row(rows, *engine, text, name);
    CHECK(std::ranges::find(read.tokens, "Y") != read.tokens.end());
  }
}

void an_unmatched_quote_does_not_invent_a_declaration(
    const cursiv::Parser& engine, const std::string& seed) {
  auto text = seed;
  const auto at = text.find("4 + 5");
  CHECK(at != std::string::npos);
  if (at == std::string::npos) return;
  text.insert(at + 1, 1, '"');
  const auto result = ct::repairedText(engine, text);
  CHECK(result.accepted && result.recovered);
  CHECK(std::find(result.tokens.begin(), result.tokens.end(), "tag") ==
        result.tokens.end());
  CHECK(std::find(result.tokens.begin(), result.tokens.end(), "width") !=
        result.tokens.end());
}

// A repair of a stray quote drops the quote, not the declarations behind it.
void a_stray_quote_costs_only_itself(const cursiv::Parser& engine,
                                     const std::string& seed) {
  for (const std::string_view name : {"Sample", "width", "height", "Shape"}) {
    auto text = seed;
    text.insert(text.find(name), "\" ");
    const auto result = engine.parse(text, cursiv::kNoCancel);
    CHECK(result.diagnostics.size() <= 2);
    for (const auto& diagnostic : result.diagnostics)
      CHECK(diagnostic.end - diagnostic.begin <= name.size() + 2);
  }
}

// The twentieth mistake of a text is told as plainly as the first.
void each_forgotten_comma_has_one_message(const cursiv::Parser& engine) {
  constexpr std::size_t kMistakes = 20;
  std::string text = "go p {";
  for (std::size_t i = 0; i < kMistakes; ++i)
    text +=
        "[ab]{1, \"x\" (1, (2, 3), 4), 5}\n"
        "[ab]{1, \"x\", (1, (2, 3), 4), 5}\n";
  text += "}\n";
  const auto result = engine.parse(text, cursiv::kNoCancel);
  CHECK(result.diagnostics.size() == kMistakes);
}

}  // namespace

void torture_dangling();
void torture_election();
void torture_optionals();
void torture_boundary();
void torture_held();

int main(int argc, char** argv) {
  ct::countExpectations();
  const bool write = argc > 1 && std::string_view(argv[1]) == "--write";
  const std::unique_ptr<cursiv::Parser> parser =
      tort::generated::Torture::createParser();
  const cursiv::Parser& engine = *parser;

  const std::string folder = CURSIV_RECOVERY_CORPUS;
  const std::string validText = ct::readFile(folder + "/00_valid.trt");
  const ct::RepairedText valid = ct::repairedText(engine, validText);

  std::vector<std::string> names;
  for (const auto& entry : std::filesystem::directory_iterator(folder))
    if (entry.path().extension() == ".trt")
      names.push_back(entry.path().filename().string());
  std::ranges::sort(names);
  std::string rows;
  for (const std::string& name : names)
    row(rows, engine, ct::readFile(folder + "/" + name), name, &valid);

  recycled_neighbour(rows);
  ct::detail::check_reference(folder, rows, write,
                              std::source_location::current());
  an_unmatched_quote_does_not_invent_a_declaration(engine, validText);
  a_stray_quote_costs_only_itself(engine, validText);
  ct::mutationOracle(engine, validText);
  deleted_pairs_keep_a_tree(engine, validText);
  each_forgotten_comma_has_one_message(engine);

  torture_dangling();
  torture_election();
  torture_optionals();
  torture_boundary();
  torture_held();

  return ct::report("torture_test");
}
