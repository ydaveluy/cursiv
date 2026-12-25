#include <cstdio>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "ConformanceTest.hpp"
#include "cursiv/Check.hpp"
#include "cursiv/engine/parser/Machine.hpp"
#include "cursiv/engine/parser/Parse.hpp"
#include "cursiv/parser/Parser.hpp"
#include "cursiv/syntax-tree/Cst.hpp"
#include "cursiv/syntax-tree/CstBuilder.hpp"
#include "cursiv/syntax-tree/ParseResult.hpp"
#include "engine/PredicateGrammar.hpp"
#include "predicatelr/generated/Suite/Module.hpp"
#include "predicatelr/generated/Suite/Table.hpp"
#include "support/CaretOffers.hpp"

namespace predicate_cases {
namespace {

using namespace tpredicate;

// The words of the text and their marks, then its diagnostics, placed from
// the end of `prefix`.
std::string words(const cursiv::Parser& parser, std::string_view prefix,
                  std::string_view text) {
  const std::string source = std::string(prefix) + std::string(text);
  const auto r = parser.parse(source, cursiv::kNoCancel);
  const auto* in = r.valueAs<ast::Items>();
  if (in == nullptr) return "-";
  std::string out;
  for (const ast::Item* i : in->items)
    out += std::string(i->text) +
           (i->type == &cursiv::kAstTypeTag<ast::Marked> ? "!" : "") + ',';
  for (const auto& d : r.diagnostics)
    out += ' ' + std::to_string(static_cast<int>(d.kind)) + '@' +
           std::to_string(d.begin - prefix.size()) + '-' +
           std::to_string(d.end - prefix.size());
  return out;
}

void values(const cursiv::Parser& parser) {
  std::string input;
  const auto read = [&](std::string_view text) {
    input = "values:" + std::string(text);
    return parser.parse(input, cursiv::kNoCancel);
  };
  for (const auto& [source, expected] : {std::pair{"tight:123", 123},
                                         {"scope: 123", 123},
                                         {"choice:123", 123},
                                         {"choice:!", 7},
                                         {"nested:123", 123},
                                         {"nested:!", 7}}) {
    const auto r = read(source);
    const auto* const got = r.valueAs<ast::Values>();
    const bool good =
        conformance_test::clean(r) && got && got->number == expected;
    if (!good) std::printf("value [%s]: expected %d\n", source, expected);
    CHECK(good);
  }
  {
    const auto r = read("append:1 ! 3");
    const auto* const got = r.valueAs<ast::Values>();
    CHECK(conformance_test::clean(r) && got && got->numbers.size() == 3);
    if (got && got->numbers.size() == 3)
      CHECK(got->numbers[0] == 1 && got->numbers[1] == 7 &&
            got->numbers[2] == 3);
  }
  {
    const auto r = read("append:999999999999999999999999999999 2");
    const auto* const got = r.valueAs<ast::Values>();
    CHECK(r.accepted && r.diagnostics.size() == 1 &&
          r.diagnostics[0].kind == cursiv::DiagnosticKind::ConversionError &&
          got && got->numbers.size() == 1 && got->numbers[0] == 2);
  }
  for (const auto& [source, expected] :
       {std::pair{"node:alpha", "alpha"}, {"node:!", ""}}) {
    const auto r = read(source);
    const auto* const got = r.valueAs<ast::Values>();
    CHECK(conformance_test::clean(r) && got && got->node &&
          got->node->text == expected && got->node->parent == got);
  }
  {
    const auto r = read("nodes:alpha ! beta");
    const auto* const got = r.valueAs<ast::Values>();
    CHECK(conformance_test::clean(r) && got && got->nodes.size() == 3);
    if (got && got->nodes.size() == 3) {
      CHECK(got->nodes[0]->text == "alpha" && got->nodes[1]->text.empty() &&
            got->nodes[2]->text == "beta");
      for (const auto* node : got->nodes) CHECK(node->parent == got);
    }
  }
}

void expect(const cursiv::Parser& parser, std::string_view prefix,
            std::string_view text, std::string_view expected) {
  const std::string got = words(parser, prefix, text);
  if (got != expected)
    std::printf("\"%.*s%.*s\": %s, expected %.*s\n",
                static_cast<int>(prefix.size()), prefix.data(),
                static_cast<int>(text.size()), text.data(), got.c_str(),
                static_cast<int>(expected.size()), expected.data());
  CHECK(got == expected);
}

}  // namespace

void run() {
  namespace gen = tpredicate::generated;
  const auto lr = gen::Suite::createParser();
  values(*lr);
  expect(*lr, "", "a b", "a,b!,");
  expect(*lr, "", "a", "a!,");
  // A guard's own reading may stop before the longer token does.
  for (const std::string_view text : {"a > b !", "a > b > c !"})
    expect(*lr, "", text, "");
  for (const std::string_view prefix : {"reach:", "reachrule:"}) {
    expect(*lr, prefix, "a b", "a,b,");
    expect(*lr, prefix, "a b>", "a,b!,");
    expect(*lr, prefix, "a b >", "a,b!,");
  }
  // These predicates keep their space-only policy, including the first gap.
  for (const std::string_view text : {"\ta b", "\na b", "a\tb", "a\nb"}) {
    const auto parsed = lr->parse(text, cursiv::kNoCancel);
    CHECK(!parsed.accepted || !parsed.diagnostics.empty());
  }
  // Every short guard shares an alphabet with LONG: a missing `!` must not
  // make each word read the remaining long suffix.
  std::string many, expected;
  for (unsigned i = 0; i != 8192; ++i) many += "a ", expected += "a,";
  expect(*lr, "", many + 'a', expected + "a!,");
  // A condition tells a dash by the blank behind it.
  expect(*lr, "dashed:", "a -b", "a,b,");
  expect(*lr, "dashedonly:", "a - b", "a,b,");
  for (const std::string_view text : {"dashed:a - b", "dashedonly:a -b"})
    CHECK(!conformance_test::clean(lr->parse(text, cursiv::kNoCancel)));
  // A condition on a terminal holds wherever that terminal could be read.
  expect(*lr, "headed:", "ab==", "ab!,");
  expect(*lr, "headed:", "ab", "ab,");
  // A condition reads its first token by its own terminals, not as the keyword
  // the parse reads there.
  expect(*lr, "labels:", "a;b:c", "a,b!,c,");
  expect(*lr, "labels:", "a;then", "a,then,");
  expect(*lr, "labels:", "a;then:c", "a,then!,c,");
  // A keyword its gap refuses, tied with a trivia: the trivia is crossed, with
  // a fault where the item still wants its `;`.
  expect(*lr, "hushed:", "if!", "if!,");
  expect(*lr, "hushed:", "aN", "a,");
  expect(*lr, "hushed:", "a N", "a,");
  expect(*lr, "hushed:", "a N b", "a,b,");
  expect(*lr, "hushed:", "a N N b N", "a,b,");
  expect(*lr, "hushed:", "=aN;", "a!,");
  expect(*lr, "hushed:", "=a N;", "a!,");
  expect(*lr, "hushed:", "=a N", "a!, 0@2-2");
  // The state that refuses `ba<` orders its insertions in a list, which holds
  // only what the state may read next.
  {
    const std::string read = "closeor:bac>", refused = "closeor:ba<";
    CHECK(conformance_test::clean(lr->parse(read, cursiv::kNoCancel)));
    CHECK(!conformance_test::clean(lr->parse(refused, cursiv::kNoCancel)));
    const auto& t = gen::Suite::kTables;
    cursiv::Cst cst(refused);
    cursiv::CstBuilder builder(cst);
    cursiv::engine::Machine machine(t, cst.text(), builder.stream(),
                                    cursiv::kNoCancel);
    CHECK(cursiv::engine::run(machine) == cursiv::engine::Exit::refused);
    const std::uint32_t state = machine.under(), list = t.insertOf[state];
    CHECK(list != 0);
    if (list != 0)
      for (std::uint32_t at = t.insertAt[list - 1]; at != t.insertAt[list];
           ++at)
        CHECK(t.insertWord[at] != cursiv::engine::kEndOfInput &&
              t.inSet(t.followOf[state], t.insertWord[at]));
  }
  // Each word opens a condition left to the caret, or none.
  {
    std::string awaited = "awaited:";
    for (int words = 0; words < 64; ++words) awaited += "a ";
    CHECK((caret_offers::offered(*lr, awaited, awaited.size()) ==
           std::vector<std::string>{"<", ">", "ID"}));
  }
  // A predicate of the last word that reads to the caret is answered by what
  // is typed there: a word typed behind `x ` makes `x` an item before the last.
  CHECK(
      (caret_offers::offered(*lr, "x ", 2) == std::vector<std::string>{"ID"}));
}

}  // namespace predicate_cases
