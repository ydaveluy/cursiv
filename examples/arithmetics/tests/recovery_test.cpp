#include <algorithm>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "arithmetics/ArithmeticsGrammar.hpp"
#include "arithmetics/generated/Arith/Module.hpp"
#include "cursiv/AstAssertions.hpp"
#include "cursiv/Check.hpp"
#include "cursiv/RecoveryLane.hpp"

namespace {
using namespace cursiv::test;

void division_at_the_caret(const cursiv::Parser& parser) {
  const std::string before = "module M 1 ";
  for (bool closed : {false, true}) {
    const auto source =
        before + "*" + std::string(400, 'a') + (closed ? "*/2;" : "2;");
    const auto result = parser.parse(source, cursiv::kNoCancel);
    std::vector<cursiv::NextFeature> next;
    parser.nextFeaturesAt(result.cst(), before.size(), before.size(), next,
                          cursiv::kNoCancel);
    const bool division =
        std::ranges::any_of(next, [&](const cursiv::NextFeature& feature) {
          const auto words =
              parser.getGrammar().terminalSpellings(feature.feature);
          return std::ranges::find(words, "/") != words.end();
        });
    CHECK(division == !closed);
  }
}

// A sum read on past a deleted token, then again from there to stand before a
// misspelt keyword: each operand still on the stack there, a product's under
// the sum too, takes its entry once.
void a_sum_read_again_before_a_misspelt_keyword(const cursiv::Parser& parser) {
  for (const std::string sum : {"1 + 2", "1 + 2 * 3"}) {
    const std::string before = "module M def a: " + sum + " : ; def c: 4; ";
    const std::string spelt = before + "def b: 3;";
    const std::string misspelt = before + "de b: 3;";
    const auto expected = parser.parse(spelt, cursiv::kNoCancel);
    const auto actual = parser.parse(misspelt, cursiv::kNoCancel);
    CHECK(actual.diagnostics.size() == 2 && expected.value != nullptr
          && actual.value != nullptr);
    if (expected.value != nullptr && actual.value != nullptr)
      expectEqualAst<arith::Arith>(*expected.value, *actual.value);
  }
}

}  // namespace

int main(int argc, char** argv) {
  countExpectations();
  const std::unique_ptr<cursiv::Parser> parser =
      arith::generated::Arith::createParser();
  division_at_the_caret(*parser);
  a_sum_read_again_before_a_misspelt_keyword(*parser);
  expectRepairs(*parser, CURSIV_RECOVERY_CORPUS, "valid.calc",
                argc > 1 && std::string_view(argv[1]) == "--write");
  return report("arithmetics_recovery_test");
}
