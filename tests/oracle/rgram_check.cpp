// One random grammar's test, compiled against the parser the build generated
// for it, or against the generator's refusal. `--may-refuse` passes the
// latter: a long run draws grammars the generator rightly refuses.
#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>

#include "oracle/rgram_lane.hpp"

#if __has_include(RGRAM_MODULE)
#include RGRAM_MODULE
#include "cursiv/engine/parser/LanguageParser.hpp"

#if RGRAM_SEED == 28110498 || RGRAM_SEED == 28111269 || RGRAM_SEED == 28111445
#include "cursiv/CstInvariants.hpp"
#endif

#if RGRAM_SEED == 28111269 || RGRAM_SEED == 28111445 || RGRAM_SEED == 584517
#include <algorithm>
#include <tuple>
#endif

#if RGRAM_SEED == 28110077 || RGRAM_SEED == 28111445 || RGRAM_SEED == 584517
#include "cursiv/engine/parser/Parse.hpp"
#include "cursiv/engine/parser/Split.hpp"
#include "cursiv/syntax-tree/CstBuilder.hpp"
#endif

#if RGRAM_SEED == 28110077 || RGRAM_SEED == 28111269 || RGRAM_SEED == 28111445
#include "support/AstText.hpp"
#endif

int main() {
  namespace g = RGRAM_NS::generated::G;
#if RGRAM_SEED == 28110077 || RGRAM_SEED == 28111445 || RGRAM_SEED == 584517
  const auto steps = [](const std::string& text) -> std::uint64_t {
    cursiv::Cst cst(text);
    cursiv::CstBuilder builder(cst);
    cursiv::engine::reserve_for(builder.stream(), text.size());
    cursiv::engine::Machine machine(g::kTables, cst.text(), builder.stream(),
                                    cursiv::kNoCancel);
    if (cursiv::engine::run(machine) != cursiv::engine::Exit::accepted) {
      std::printf("rgram %u: expected to read \"%s\"\n", RGRAM_SEED,
                  text.c_str());
      return 0;
    }
    return machine.explored;
  };
#endif
#if RGRAM_SEED == 28110077
  // Spaced tokens keep recursive optional prefixes alive until their end.
  for (const char token : {'a', 'd'}) {
    std::string text(1, token);
    for (unsigned i = 1; i < 4; ++i) text += std::string(" ") + token;
    const auto shortWork = steps(text);
    for (unsigned i = 4; i < 8; ++i) text += std::string(" ") + token;
    const auto longWork = steps(text);
    if (shortWork == 0 || longWork == 0 || longWork >= 8 * shortWork ||
        longWork > 100000) {
      std::printf(
          "rgram %u: spaced %c exploration grew from %llu to %llu steps\n",
          RGRAM_SEED, token, static_cast<unsigned long long>(shortWork),
          static_cast<unsigned long long>(longWork));
      return 1;
    }
  }
  const auto contiguous = steps(std::string(64, 'd'));
  if (contiguous == 0 || contiguous > 100000) {
    std::printf("rgram %u: contiguous d exploration took %llu steps\n",
                RGRAM_SEED, static_cast<unsigned long long>(contiguous));
    return 1;
  }
#endif
  const auto parser = g::createParser();
  const auto reflection = g::createAstReflection();
#if RGRAM_SEED == 584517
  // A guard inspects a shared stack while an empty recursion goes round, in
  // a text that is read and in one that is repaired.
  const auto guarded =
      steps("d  \n a d  \n cba\nb\ndd c  \n c c d  \n a  \n c\n");
  if (guarded == 0 || guarded > 1000000) {
    std::printf("rgram %u: the guarded recursion took %llu steps\n", RGRAM_SEED,
                static_cast<unsigned long long>(guarded));
    return 1;
  }
  (void)parser->parse("cbabdd c c c da\n", cursiv::kNoCancel);
  // Deferred insertions that tie the repair wait behind it: one insertion
  // repairs the text.
  const auto tied = parser->parse("ba a\nbb a\nd b\n", cursiv::kNoCancel);
  const auto edits = std::ranges::count_if(tied.diagnostics, [](const auto& d) {
    return d.kind != cursiv::DiagnosticKind::Bounded;
  });
  if (!tied.accepted || edits != 1 ||
      tied.diagnostics[0].kind != cursiv::DiagnosticKind::Inserted) {
    std::printf("rgram %u: one insertion repairs a tied run\n", RGRAM_SEED);
    return 1;
  }
#endif
#if RGRAM_SEED == 28110077
  const auto chosen =
      parser->parse("dd d\nddaddd\nd\nb d d", cursiv::kNoCancel);
  std::string tree;
  if (chosen.value != nullptr)
    support::ast_of(*reflection, *chosen.value, tree);
  if (!chosen.accepted || !chosen.diagnostics.empty() ||
      tree !=
          "N0{children0=N1{children0=Td{} children1=N1{children0=Td{} "
          "children1=N1{children0=Td{} children1=N0{children0=N2{} } } } } "
          "children1=Td{} }") {
    std::printf("rgram %u: optional prefixes elected the wrong tree: %s\n",
                RGRAM_SEED, tree.c_str());
    return 1;
  }
#endif
  auto tables = g::kTables;
  tables.predict = nullptr;
  const cursiv::engine::Language language{tables, g::kAst, g::kGrammar};
  const cursiv::engine::LanguageParser election(language);
#if RGRAM_SEED == 28110498
  // A region rereads the gap after an empty node before recovery deletes it.
  const cursiv::Parser* const readings[] = {parser.get(), &election};
  for (const auto* reading : readings) {
    constexpr std::string_view text = "ab ac";
    const auto result = reading->parse(text, cursiv::kNoCancel);
    const auto cst =
        cursiv::fuzzer::detail::CstInvariants{}.run(result.cst(), text);
    if (!result.accepted || !cst.ok) {
      std::printf("rgram %u: reread gap: CST record %u: %s\n", RGRAM_SEED,
                  cst.at, cst.why.c_str());
      return 1;
    }
  }
#endif
#if RGRAM_SEED == 28111269 || RGRAM_SEED == 28111445
  // Ambiguous recursive prefixes agree with and without prediction.
#if RGRAM_SEED == 28111269
  constexpr std::string_view text =
      "c  \n d a\nd c\nd a  \n d d  \n d\nddd d\n";
#else
  constexpr std::string_view text = "b b b d  \n b b\nd\nbd\nb\nb a c b";
  const auto work = steps(std::string(text));
  if (work == 0 || work > 1000000) {
    std::printf("rgram %u: recursive prefixes took %llu steps\n", RGRAM_SEED,
                static_cast<unsigned long long>(work));
    return 1;
  }
#endif
  const cursiv::ParseResult readings[] = {
      parser->parse(text, cursiv::kNoCancel),
      election.parse(text, cursiv::kNoCancel)};
  std::string trees[2], spans[2];
  for (unsigned i = 0; i < 2; ++i) {
    const auto& result = readings[i];
#if RGRAM_SEED == 28111445
    if (!result.accepted || !result.diagnostics.empty()) {
      std::printf(
          "rgram %u: recursive prefixes, prediction %s: expected a clean "
          "parse\n",
          RGRAM_SEED, i == 0 ? "enabled" : "disabled");
      return 1;
    }
#endif
    const auto cst =
        cursiv::fuzzer::detail::CstInvariants{}.run(result.cst(), text);
    if (!cst.ok) {
      std::printf(
          "rgram %u: recursive prefixes, prediction %s: CST record %u: %s\n",
          RGRAM_SEED, i == 0 ? "enabled" : "disabled", cst.at, cst.why.c_str());
      return 1;
    }
    if (result.value != nullptr) {
      support::ast_of(*reflection, *result.value, trees[i]);
      support::spans_of(*reflection, result.cst(), *result.value, spans[i]);
    }
  }
  const auto& chosen = readings[0];
  const auto& full = readings[1];
  const auto diagnostic = [](const cursiv::ParseDiagnostic& d) {
    return std::tie(d.kind, d.mixedIndent, d.element, d.also, d.begin, d.end,
                    d.message);
  };
  bool same = chosen.accepted == full.accepted && chosen.error == full.error &&
              chosen.cst().entryRoot() == full.cst().entryRoot() &&
              support::records(chosen.cst()) == support::records(full.cst()) &&
              trees[0] == trees[1] && spans[0] == spans[1] &&
              std::ranges::equal(chosen.diagnostics, full.diagnostics, {},
                                 diagnostic, diagnostic);
  if (same)
    for (cursiv::NodeId i = 0; i < chosen.cst().size(); ++i)
      if (chosen.cst()[i].engine() != full.cst()[i].engine()) same = false;
  if (!same) {
    std::printf(
        "rgram %u: recursive prefixes differ with and without prediction\n",
        RGRAM_SEED);
    return 1;
  }
#endif
  const int verdict =
      cursiv::rgram_lane(RGRAM_SEED, *parser, *reflection, 128,
                         g::kTables.predict ? &election : nullptr);
#if RGRAM_SEED == 584517
  // None of its documents has one tree: the reads above are what it checks.
  if (verdict == cursiv::kRgramUnjudged) return 0;
#endif
  return verdict;
}
#else
int main(int argc, char** argv) {
  std::ifstream in(RGRAM_REFUSED);
  const std::string why(std::istreambuf_iterator<char>(in), {});
  std::printf("rgram %d: refused by the generator\n%s", RGRAM_SEED,
              why.c_str());
  return argc > 1 && std::string_view(argv[1]) == "--may-refuse" ? 0 : 1;
}
#endif
