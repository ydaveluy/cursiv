#include <array>
#include <cstdio>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "ConformanceTest.hpp"
#include "cursiv/Check.hpp"
#include "cursiv/engine/parser/Machine.hpp"
#include "cursiv/engine/parser/Parse.hpp"
#include "cursiv/parser/Parser.hpp"
#include "cursiv/syntax-tree/AstBuildError.hpp"
#include "cursiv/syntax-tree/Cst.hpp"
#include "cursiv/syntax-tree/CstBuilder.hpp"
#include "cursiv/syntax-tree/ParseResult.hpp"
#include "engines/shared/CaretOffers.hpp"
#include "engines/shared/ConformanceGrammars.hpp"
#include "engines/shared/SectionPredicateGrammar.hpp"
#include "hushedlr/generated/Hushed/Module.hpp"
#include "sectionpredicatelr/generated/Suite/Module.hpp"
#include "sectionpredicatelr/generated/Suite/Table.hpp"

namespace section_predicate_cases {

// A predicate in an embedded grammar reads what the grammar alone reads: its
// text ends where the section does.

namespace {

using namespace tsecpred;

std::string items(const ast::Items* in) {
  if (in == nullptr) return "-";
  std::string out;
  for (const ast::Item* i : in->items)
    out += std::string(i->text) +
           (i->type == &cursiv::kAstTypeTag<ast::Marked> ? "!" : "") + ',';
  return out;
}

std::string diagnostics(const cursiv::ParseResult& r, int shift) {
  std::string out;
  for (const auto& d : r.diagnostics)
    out += ' ' + std::to_string(static_cast<int>(d.kind)) + '@' +
           std::to_string(static_cast<int>(d.begin) - shift) + '-' +
           std::to_string(static_cast<int>(d.end) - shift);
  return out;
}

struct Reader {
  const cursiv::Parser& parser;
  std::string_view prefix;

  std::string source(std::string_view text) const {
    return std::string(prefix) + std::string(text);
  }
};

std::string alone(const Reader& p, std::string_view text) {
  const std::string source = p.source(text);
  const auto r = p.parser.parse(source, cursiv::kNoCancel);
  return items(r.valueAs<ast::Items>()) + diagnostics(r, p.prefix.size());
}

std::string embedded(const Reader& p, std::string_view text) {
  const std::string host = p.source('<' + std::string(text) + '>');
  const auto r = p.parser.parse(host, cursiv::kNoCancel);
  const auto* d = r.valueAs<ast::Doc>();
  const std::string tree = d == nullptr || d->blocks.size() != 1
                               ? "-"
                               : items((*d->blocks.begin())->items);
  return tree + diagnostics(r, p.prefix.size() + 1);
}

void same(const Reader& one, const Reader& host, std::string_view text) {
  const auto a = alone(one, text);
  const auto b = embedded(host, text);
  if (a != b)
    std::printf("\"%.*s\": alone %s, embedded %s\n",
                static_cast<int>(text.size()), text.data(), a.c_str(),
                b.c_str());
  CHECK(a == b);
}

void section_values(const cursiv::Parser& parser) {
  std::string input;
  const auto read = [&](std::string_view text) {
    input = "values:" + std::string(text);
    return parser.parse(input, cursiv::kNoCancel);
  };
  for (const auto& [source, expected] : {std::pair{"direct:[ 123 ]", 123},
                                         {"tight:[ 123 ]", 123},
                                         {"scope:[ 123 ]", 123},
                                         {"choice:[ 123 ]", 123},
                                         {"choice:!", 7},
                                         {"nested:[ 123 ]", 123},
                                         {"nested:!", 7},
                                         {"measure:[ 12 ]", 4}}) {
    const auto r = read(source);
    const auto* values = r.valueAs<ast::Values>();
    const bool good =
        conformance_test::clean(r) && values && values->number == expected;
    if (!good)
      std::printf("section value [%s]: expected %d\n", source, expected);
    CHECK(good);
  }
  {
    const auto r = read("append:[1] ! [ 3 ]");
    const auto* values = r.valueAs<ast::Values>();
    CHECK(conformance_test::clean(r) && values && values->numbers.size() == 3);
    if (values && values->numbers.size() == 3)
      CHECK(values->numbers[0] == 1 && values->numbers[1] == 7 &&
            values->numbers[2] == 3);
  }
  {
    const auto r = read("append:[999999999999999999999999999999] [2]");
    const auto* values = r.valueAs<ast::Values>();
    CHECK(r.accepted && r.diagnostics.size() == 1 &&
          r.diagnostics[0].kind == cursiv::DiagnosticKind::ConversionError &&
          values && values->numbers.size() == 1 && values->numbers[0] == 2);
  }
  for (const auto& [source, expected] :
       {std::pair{"node:( alpha )", "alpha"}, {"node:!", ""}}) {
    const auto r = read(source);
    const auto* values = r.valueAs<ast::Values>();
    CHECK(conformance_test::clean(r) && values && values->node &&
          values->node->text == expected && values->node->parent == values);
  }
  {
    const auto r = read("nodes:(alpha) ! ( beta )");
    const auto* values = r.valueAs<ast::Values>();
    CHECK(conformance_test::clean(r) && values && values->nodes.size() == 3);
    if (values && values->nodes.size() == 3) {
      CHECK(values->nodes[0]->text == "alpha" &&
            values->nodes[1]->text.empty() && values->nodes[2]->text == "beta");
      for (const auto* node : values->nodes) CHECK(node->parent == values);
    }
  }
  // A choice read past `<`, a token that opens a section elsewhere only.
  for (const auto& [source, expected] :
       {std::pair{"pair:< a", "<a"}, {"pair:<b", "<b"}}) {
    const auto r = read(source);
    const auto* values = r.valueAs<ast::Values>();
    CHECK(conformance_test::clean(r) && values && values->text == expected);
  }
  {
    const auto r = read("text:[ 12 ]");
    const auto* values = r.valueAs<ast::Values>();
    CHECK(conformance_test::clean(r) && values && values->text == "[12]");
  }
}

}  // namespace

void run() {
  namespace gen = tsecpred::generated;
  const auto lr = gen::Suite::createParser();
  section_values(*lr);
  const auto standalone = gen::Hushed::createParser();
  const Reader hushed{*standalone, ""};
  CHECK(alone(hushed, "if!") == "if!,");
  const Reader inHushed{*lr, "inhushed:"};
  same(hushed, inHushed, "if!");
  for (std::string_view text : {"GO!", "%!", ":!", "if-"})
    same(hushed, inHushed, text);
  CHECK(embedded(inHushed, "GO!") == "GO!,");
  CHECK(embedded(inHushed, "%!") == "%!,");
  CHECK(embedded(inHushed, ":!") == "");
  CHECK(embedded(inHushed, "if-") == "");
  const Reader last{*lr, ""};
  const Reader inLast{*lr, "inlast:"};
  const Reader reach{*lr, "reach:"};
  const Reader inReach{*lr, "inreach:"};
  const Reader inReachRule{*lr, "inreachrule:"};
  for (const std::string_view text : {"a", "a b", "a b c", "ab cd", " a b "}) {
    same(last, inLast, text);
    same(reach, inReach, text);
    same(reach, inReachRule, text);
  }
  CHECK(alone(last, "a b") == "a,b!,");
  CHECK(alone(reach, "a b") == "a,b,");
  // These predicates retain their space-only policy, including the first gap.
  for (const std::string_view text : {"\ta b", "\na b", "a\tb", "a\nb"}) {
    const std::string source = last.source(text);
    const auto parsed = last.parser.parse(source, cursiv::kNoCancel);
    CHECK(!parsed.accepted || !parsed.diagnostics.empty());
  }
  // A delimiter inside a longer token does not end the section, even when
  // the guard's own reading stops before that token does.
  for (const std::string_view text : {"a > b !", "a > b > c !"}) {
    same(last, inLast, text);
    CHECK(alone(last, text).empty());
  }
  // Every short guard shares an alphabet with LONG. A missing `!` must not
  // make section bounding read the remaining long suffix at every word.
  std::string words;
  for (unsigned i = 0; i != 8192; ++i) words += "a ";
  words += 'a';
  same(last, inLast, words);
  // A token left open in a section ends at the token that closes the section:
  // what it holds stays the author's, and the next block stands.
  {
    const auto blocks = [&](std::string_view text) {
      const std::string source = "inquoted:" + std::string(text);
      const auto r = lr->parse(source, cursiv::kNoCancel);
      std::string out;
      if (const auto* d = r.valueAs<ast::Doc>())
        for (const ast::Block* b : d->blocks) out += items(b->items) + '|';
      return out;
    };
    CHECK(blocks("<a \"b c> <d>") == "a,\"b c,|d,|");
    CHECK(blocks("<a /* b c> <d>") == "a,|d,|");
    const std::string body(256, 'b');
    CHECK(blocks("<a \"" + body + "> <d>") == "a,\"" + body + ",|d,|");
    CHECK(blocks("<a /*" + body + "> <d>") == "a,|d,|");
  }
  // A keyword its gap refuses, tied with a trivia in front of the token that
  // closes the section: the trivia is crossed and the section ends there, with
  // a fault where the item still wants its `;`.
  {
    const auto blocks = [&](std::string_view text) {
      const std::string source = "inhushed:" + std::string(text);
      const auto r = lr->parse(source, cursiv::kNoCancel);
      std::string out;
      if (const auto* d = r.valueAs<ast::Doc>())
        for (const ast::Block* b : d->blocks) out += items(b->items) + '|';
      return out + diagnostics(r, 0);
    };
    CHECK(blocks("<aN>") == "a,|");
    CHECK(blocks("<a N>") == "a,|");
    CHECK(blocks("<a N b>") == "a,b,|");
    CHECK(blocks("<a N N b N>") == "a,b,|");
    CHECK(blocks("<=aN;>") == "a!,|");
    CHECK(blocks("<=a N;>") == "a!,|");
    CHECK(blocks("<=a N>") == "a!,| 0@12-12");
    CHECK(blocks("<=a N > <b>") == "a!,|b,| 0@12-12");
  }
  // The state that refuses `<ba>` orders its insertions in a list, which holds
  // only what the state may read next: no end of input, and no token that
  // closes the section where only a condition names it.
  {
    const std::string read = "incloseor:<bac>", refused = "incloseor:<ba>";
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
  // A predicate of the last word that reads to the caret is answered by what
  // is typed there: behind `x ` the word is the last one on the document's
  // text, and a word typed after it makes `x` an item before the last.
  CHECK(
      (caret_offers::offered(*lr, "x ", 2) == std::vector<std::string>{"ID"}));
}

}  // namespace section_predicate_cases

namespace conformance_section_close_cases {

// A condition in an embedded grammar reads nothing past the section, however
// the host spells the token that closes it: `lit<"a"> + &lit<"]">` refuses
// `[a]`, `lit<"a"> + &eof` reads it.

using conformance_test::Entry;
using conformance_test::expect;

void run() {
  cursiv::test::countExpectations();

  const Entry atClose{"atclosehost:"};
  expect(atClose, "[a]", false);

  const Entry namedClose{"namedclosehost:"};
  expect(namedClose, "[a]", false);

  const Entry atEnd{"atendhost:"};
  expect(atEnd, "[a]", true);

  const Entry namedEnd{"namedendhost:"};
  expect(namedEnd, "[a]", true);

  const Entry bare{"barehost:"};
  expect(bare, "[a]", true);

  const Entry folded{"foldedhost:"};
  expect(folded, "[ÉTÉ]", true);
  expect(folded, "[Été]", true);

  const Entry absentClose{"absentclosehost:"};
  expect(absentClose, "[a]", true);

  const Entry followed{"followedhost:"};
  expect(followed, "[a];", true);
  expect(followed, "[a]", false);
}

}  // namespace conformance_section_close_cases
