#include <cstddef>
#include <initializer_list>
#include <string>
#include <string_view>
#include <utility>
#include <variant>

#include "cursiv/Check.hpp"
#include "cursiv/grammar/Grammar.hpp"
#include "cursiv/parser/Parser.hpp"
#include "cursiv/syntax-tree/AstReflection.hpp"
#include "cursiv/syntax-tree/ParseResult.hpp"
#include "engine/EofRegionAst.hpp"
#include "eofpurelr/generated/PureBase/Module.hpp"
#include "eofregionlr/generated/Suite/Module.hpp"
#include "support/Checks.hpp"

namespace {

// Reads each text clean, as the tree `spell` writes, sound from its root.
template <class Root>
void check_trees(
    const cursiv::Parser& parser,
    std::initializer_list<std::pair<std::string_view, std::string_view>> cases,
    std::string (*spell)(const Root&)) {
  static const auto reflection =
      teofregion::generated::Suite::createAstReflection();
  for (const auto& [source, expected] : cases) {
    const auto r = read_clean(parser, source);
    const auto* const root = r.valueAs<Root>();
    same_text(source, root != nullptr ? spell(*root) : "<no tree>", expected);
    if (root != nullptr) check_tree(*reflection, r.cst(), *root, nullptr);
  }
}

}  // namespace

namespace eof_region_cases {

namespace {

// The parts of a document apart, an island as its words in brackets.
std::string spell(const teofregion::Document& document) {
  std::string out;
  for (const auto& part : document.parts) {
    if (!out.empty()) out += '|';
    if (const auto* const text = std::get_if<std::string_view>(&part)) {
      out += *text;
      continue;
    }
    out += '[';
    for (const auto word : std::get<teofregion::Island*>(part)->words)
      out += word;
    out += ']';
  }
  return out;
}

void the_end_closes_an_island(const cursiv::Parser& parser) {
  check_trees(parser,
              {{"island:a <? x ?> b", "a |[x]| b"},
               {"island:a <? x   ", "a |[x]"},
               {"island:a <?   ", "a |[]"}},
              spell);
  rejects(parser, "island:<? x bad");
}

// Each rule on the way to the end reads the blanks before it as its own region
// says.
void the_end_is_read_in_the_region_that_names_it(const cursiv::Parser& parser) {
  for (const std::string_view source :
       {"chain:inner",      "chain:inner   ",  "chain:ref-inner   ",
        "chain:node   ",    "chain:directx",   "chain:callx",
        "chain:choice:",    "chain:choice:x",  "chain:choice:#",
        "chain:choice:x##", "chain:choice: y", "chain:more: ",
        "chain:implied:  ", "chain:implied:;", "chain:closed:  ",
        "chain:closed:}",   "chain:first:  ",  "chain:first:",
        "chain:second:  ",  "chain:second:",   "chain:gap:",
        "chain:after ",     "chain:twice  "}) {
    const auto r = read_clean(parser, source);
    CHECK(r.valueAs<teofregion::ChainDocument>());
  }
  for (const std::string_view source :
       {"chain:outer   ", "chain:ref-outer   ", "chain:directx   ",
        "chain:callx   ", "chain:choice: ", "chain:choice:# ",
        "chain:choice: #", "chain:choice:y ", "chain:more:", "chain:implied:; ",
        "chain:closed:} ", "chain:gap: ", "chain:after"})
    rejects(parser, source);
}

void an_empty_node_at_the_end_has_a_record(const cursiv::Parser& parser) {
  const auto r = read_clean(parser, "chain:node   ");
  const auto* const doc = r.valueAs<teofregion::ChainDocument>();
  CHECK(doc && doc->empty && doc->empty->parent == doc);
  if (doc && doc->empty)
    CHECK(!parser.getGrammar().recordIsLiteral(r.cst()[doc->empty->cstNodeId]));
}

void what_the_end_refuses_is_deleted(const cursiv::Parser& parser) {
  // A line end and the blanks behind it, which no mode on the stack reads,
  // go in one deletion before the end.
  const auto blanks = parser.parse("chain:choice: y\n     ", cursiv::kNoCancel);
  CHECK(blanks.accepted && blanks.diagnostics.size() == 1 &&
        blanks.diagnostics[0].kind == cursiv::DiagnosticKind::Deleted &&
        blanks.diagnostics[0].begin == 15 && blanks.diagnostics[0].end == 21);
  // A keyword misspelt is read again, and the blank the end refuses goes
  // alone.
  const auto misspelt = parser.parse("chain:choe:# ", cursiv::kNoCancel);
  CHECK(misspelt.accepted && misspelt.diagnostics.size() == 2 &&
        misspelt.diagnostics[0].kind == cursiv::DiagnosticKind::Replaced &&
        misspelt.diagnostics[1].kind == cursiv::DiagnosticKind::Deleted &&
        misspelt.diagnostics[1].begin == 12 &&
        misspelt.diagnostics[1].end == 13);
}

void a_grammar_may_read_the_end_alone() {
  const auto parser = teofregion::generated::PureBase::createParser();
  for (const std::string_view source : {"", " ", "   "}) {
    const auto r = read_clean(*parser, source);
    CHECK(r.valueAs<teofregion::ChainDocument>());
  }
  rejects(*parser, " x");
}

}  // namespace

void run(const cursiv::Parser& parser) {
  the_end_closes_an_island(parser);
  the_end_is_read_in_the_region_that_names_it(parser);
  an_empty_node_at_the_end_has_a_record(parser);
  what_the_end_refuses_is_deleted(parser);
  a_grammar_may_read_the_end_alone();
}

}  // namespace eof_region_cases

namespace nullable_region_cases {

namespace {

using namespace tnullableregion;

// A block as its value: nothing, a number, or a string as its hole.
std::string spell(const Block& block) {
  if (block.value == nullptr) return "";
  if (const auto* const n = cursiv::ast_cast<Number>(block.value))
    return std::string(n->text);
  const auto* const s = cursiv::ast_cast<String>(block.value);
  return s != nullptr && s->hole != nullptr ? "#{" + spell(*s->hole) + "}"
                                            : "<other>";
}

}  // namespace

void run(const cursiv::Parser& parser) {
  check_trees(parser,
              {{"nullable:", ""},
               {"nullable:  # empty\n", ""},
               {"nullable:1", "1"},
               {"nullable:\"#{}\"", "#{}"},
               {"nullable:\"#{ 1 }\"", "#{1}"},
               {"nullable:\"#{# comment\n 1}\"", "#{1}"},
               {"nullable:\"#{\"#{2}\"}\"", "#{#{2}}"}},
              spell);
  for (const std::string_view source :
       {"nullable:x", "nullable:\"#{1 2}\"", "nullable:\"#{1} x\"",
        "nullable:\"#{1} \"", "nullable:\"#{1}"})
    rejects(parser, source);
}

}  // namespace nullable_region_cases

namespace regional_read_mode_cases {

namespace {

using namespace tregionalreadmode;

// A node as its name, or its type and the text it holds, then its arguments.
std::string spell(const Node& node) {
  std::string out(node.name);
  if (cursiv::ast_cast<Text>(&node)) out = '\'' + out + '\'';
  if (cursiv::ast_cast<Block>(&node)) out = "block";
  if (cursiv::ast_cast<Echo>(&node)) out = "echo";
  for (std::size_t i = 0; i < node.args.size(); ++i)
    out += (i == 0 ? '(' : ',') + spell(*node.args[i]);
  return node.args.empty() ? out : out + ')';
}

std::string spell(const Doc& doc) {
  std::string out;
  for (const Node* const item : doc.items) out += spell(*item);
  return out;
}

}  // namespace

// A `?` or `(` operand ends before `?>`, which implies the `;`.
void run(const cursiv::Parser& parser) {
  check_trees<Doc>(
      parser,
      {{"regional: \n// html<?php echo 1;?> \t ",
        "' \n// html'block(echo(1))' \t '"},
       {"regional:<?= 1 ?>", "block(echo(1))"},
       {"regional:<?= 1 ?> \t ", "block(echo(1))' \t '"},
       {"regional:<?php echo 1;?>tail", "block(echo(1))'tail'"},
       {"regional:<?php echo 1;?>\nhtml", "block(echo(1))'html'"},
       {"regional:<?php echo 1; \t ", "block(echo(1))"},
       {"regional:<?php echo 1;?>", "block(echo(1))"},
       {"regional:<?php echo a ? b : c ?> \t ", "block(echo(a(b,c)))' \t '"},
       {"regional:<?php echo a(b) ?> \t ", "block(echo(a(b)))' \t '"}},
      spell);
}

}  // namespace regional_read_mode_cases

namespace byte_condition_cases {

namespace {

std::string spell(const tbytecond::ast::Doc& doc) {
  std::string out;
  for (const auto* const item : doc.items) {
    if (!out.empty()) out += '|';
    out += item->text;
  }
  return out;
}

}  // namespace

// `!byte` stands before a token longer than one byte, `!any` before one longer
// than one character. `eof`, and `!byte` in a token, is the end of the text.
void run(const cursiv::Parser& parser) {
  check_trees(parser,
              {{"bytecond:byte:ab", "ab"},
               {"bytecond:byte:é", "é"},
               {"bytecond:any:ab", "ab"},
               {"bytecond:any:éé", "éé"},
               {"bytecond:end:ab", "ab"},
               {"bytecond:more:ab", "ab"},
               {"bytecond:stop:", ""},
               {"bytecond:tbyte:x", "x"},
               {"bytecond:teof:x", "x"}},
              spell);
  for (const std::string_view source :
       {"bytecond:byte:a", "bytecond:byte:\xE9",
        "bytecond:byte:", "bytecond:any:a", "bytecond:any:é",
        "bytecond:end:", "bytecond:more:", "bytecond:stop:a",
        "bytecond:tbyte:xy", "bytecond:teof:xy"})
    rejects(parser, source);
}

}  // namespace byte_condition_cases

int main() {
  const auto parser = teofregion::generated::Suite::createParser();
  eof_region_cases::run(*parser);
  nullable_region_cases::run(*parser);
  regional_read_mode_cases::run(*parser);
  byte_condition_cases::run(*parser);
  return cursiv::test::report("EofRegion_integration_test");
}
