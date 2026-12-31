#include <algorithm>
#include <chrono>
#include <cstdio>
#include <initializer_list>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "cursiv/Check.hpp"
#include "cursiv/FuzzLane.hpp"
#include "cursiv/parser/Parser.hpp"
#include "cursiv/syntax-tree/ParseResult.hpp"
#include "engine/InfixOperatorsGrammar.hpp"
#include "engine/UnaryLevelsGrammar.hpp"
#include "infixoperatorslr/generated/Suite/Module.hpp"
#include "support/CaretOffers.hpp"
#include "support/Checks.hpp"
#include "support/Slowdown.hpp"
#include "unarylevelslr/generated/Suite/Module.hpp"

namespace infix_operators_cases {

// Operators written in place as sequences: each reads as an
// unnamed data rule, with its trivia and its conditions, and hands over its
// parts joined.

namespace {

using namespace tinfixop;

std::string_view name_of(Op op) {
  return op == Op::equal ? "equal" : "NOTEQUAL";
}

std::string_view name_of(Mark mark) {
  static constexpr std::string_view kNames[] = {
      "unset", "power", "slash", "divide", "plus", "minus", "le",   "ge",
      "less",  "more",  "MOD",   "REM",    "neg",  "inv",   "bang", "query"};
  return kNames[static_cast<unsigned>(mark)];
}

std::string spelled(const ast::Expr& expr) {
  const auto binary = [](const auto& node, std::string_view op) {
    return '(' + spelled(*node.left) + ' ' + std::string(op) + ' ' +
           spelled(*node.right) + ')';
  };
  if (const auto* const name = cursiv::ast_cast<ast::Name>(&expr))
    return std::string(name->name);
  if (const auto* const listed = cursiv::ast_cast<ast::Listed>(&expr)) {
    std::string out;
    for (const ast::Expr* const item : listed->items)
      out += '[' + spelled(*item) + ']';
    return out;
  }
  if (const auto* const pre = cursiv::ast_cast<ast::MarkedPrefix>(&expr))
    return '(' + std::string(name_of(pre->op)) + ' ' + spelled(*pre->operand) +
           ')';
  if (const auto* const post = cursiv::ast_cast<ast::MarkedPostfix>(&expr))
    return '(' + spelled(*post->operand) + ' ' +
           std::string(name_of(post->op)) + ')';
  if (const auto* const marked = cursiv::ast_cast<ast::Marked>(&expr))
    return binary(*marked, name_of(marked->op));
  if (const auto* const text = cursiv::ast_cast<ast::Text>(&expr))
    return binary(*text, text->op);
  const auto& coded = static_cast<const ast::Coded&>(expr);
  return binary(coded, name_of(coded.op));
}

// The expression, behind the member written directly where there is one.
void check(const cursiv::Parser& parser, std::string_view tag,
           std::string_view text, std::string_view expected) {
  const std::string source = std::string(tag) + std::string(text);
  const cursiv::ParseResult r = parser.parse(source, cursiv::kNoCancel);
  std::string got = "<refused>";
  if (r.accepted && r.diagnostics.empty()) {
    if (const auto* const doc = r.valueAs<ast::Doc>(); doc && doc->value)
      got = spelled(*doc->value);
    if (const auto* const doc = r.valueAs<ast::MarkedDoc>(); doc && doc->value)
      got = std::string(name_of(doc->direct)) + ' ' + spelled(*doc->value);
  }
  same_text(source, got, expected);
}

void a_sequence_hands_over_its_parts_joined(const cursiv::Parser& p) {
  check(p, "collected:", "a + b + c", "[[a][b]][c]");
  check(p, "joined:", "a NOT EQUAL b", "(a NOTEQUAL b)");
  check(p, "enumerated:", "a NOT EQUAL b", "(a NOTEQUAL b)");
  for (const auto& [text, doc] :
       {std::pair{"joined:a NOT EQUAL b", "Infix negation."},
        std::pair{"stated:NOT SAME", "Prefix negation."}}) {
    const auto parsed = p.parse(text, cursiv::kNoCancel);
    std::string_view found;
    for (cursiv::NodeId id = 0; id < parsed.cst().size(); ++id)
      if (parsed.cst()[id].subtreeSize == 1 && parsed.cst().text(id) == "NOT")
        found = p.getGrammar().recordDoc(parsed.cst()[id]);
    CHECK(found == doc);
  }
  CHECK(p.getGrammar().spellingDoc("NOT").empty());
}

void trivia_stands_inside_the_sequence(const cursiv::Parser& p) {
  check(p, "joined:", "a NOT   EQUAL b", "(a NOTEQUAL b)");
  check(p, "joined:", "a NOT\n\tEQUAL b", "(a NOTEQUAL b)");
  check(p, "joined:", "a NOT b", "<refused>");
  check(p, "joined:", "a EQUAL b", "<refused>");
}

void a_chain_of_the_sequence_groups_by_the_level(const cursiv::Parser& p) {
  check(p, "joined:", "a NOT EQUAL b NOT EQUAL c",
        "((a NOTEQUAL b) NOTEQUAL c)");
  check(p, "joined:", "a NOT EQUAL (b NOT EQUAL c)",
        "(a NOTEQUAL (b NOTEQUAL c))");
}

void a_sequence_groups_as_its_level_says(const cursiv::Parser& p) {
  check(p, "grouped:", "a A B b A B c", "((a AB b) AB c)");
  check(p, "grouped:", "a C D b C D c", "(a CD (b CD c))");
  check(p, "grouped:", "a E F b", "(a EF b)");
  check(p, "grouped:", "a E F b E F c", "<refused>");
  check(p, "grouped:", "a E F b A B c", "(a EF (b AB c))");
  // Behind the chain's operand, a caret is offered no operator of its step.
  const std::string chained = "grouped:a E F b ";
  const std::vector<std::string> offered = caret_offers::offered(
      p, chained, static_cast<cursiv::TextOffset>(chained.size()));
  CHECK(std::ranges::find(offered, "E") == offered.end());
  CHECK(std::ranges::find(offered, "A") != offered.end());
}

void a_terminal_keeps_its_value(const cursiv::Parser& p) {
  check(p, "terminal:", "a = b", "(a equal b)");
  check(p, "terminal:", "a != b", "(a NOTEQUAL b)");
  check(p, "terminal:", "a = b = c", "((a equal b) equal c)");
}

void conditions_around_one_element_keep_its_value(const cursiv::Parser& p) {
  check(p, "rowed:", "[a-b]", "[[(a - b)]]");
  check(p, "rowed:", "[a- b]", "[[(a - b)]]");
  check(p, "rowed:", "[a - b]", "[[(a - b)]]");
  check(p, "rowed:", "[a -b]", "[[a][b]]");
  check(p, "guarded:", "a = (b)", "(a equal b)");
  check(p, "guarded:", "a = b", "<refused>");
  check(p, "lead:", "a = b", "(a equal b)");
  check(p, "lead:", "a\n= b", "<refused>");
}

void conditions_stand_inside_the_sequence(const cursiv::Parser& p) {
  check(p, "between:", "a NOT EQUAL b", "(a NOTEQUAL b)");
  check(p, "between:", "a NOT\nEQUAL b", "<refused>");
}

void adjacency_holds_inside_the_sequence(const cursiv::Parser& p) {
  check(p, "adjacent:", "a >> b", "(a >> b)");
  check(p, "adjacent:", "a > > b", "<refused>");
  check(p, "adjacent:", "a > b", "<refused>");
}

void a_region_stays_with_its_sequence(const cursiv::Parser& p) {
  check(p, "tight:", "a >> b", "(a >> b)");
  check(p, "tight:", "a > > b", "<refused>");
  check(p, "tight:", "a > b", "<refused>");
}

void sequences_sharing_a_first_token_are_told_apart(const cursiv::Parser& p) {
  check(p, "shared:", "a IS EQUAL b", "(a ISEQUAL b)");
  check(p, "shared:", "a IS LIKE b", "(a ISLIKE b)");
  check(p, "shared:", "a IS LIKE b IS EQUAL c", "(a ISLIKE (b ISEQUAL c))");
  check(p, "shared:", "a IS EQUAL b IS LIKE c", "((a ISEQUAL b) ISLIKE c)");
  check(p, "shared:", "a IS LIKE b IS LIKE c", "((a ISLIKE b) ISLIKE c)");
}

void a_sequence_is_one_arm_of_a_choice(const cursiv::Parser& p) {
  check(p, "arm:", "a + b", "(a + b)");
  check(p, "arm:", "a NOT EQUAL b", "(a NOTEQUAL b)");
  check(p, "arm:", "a + b NOT EQUAL c + d", "(((a + b) NOTEQUAL c) + d)");
}

void as_names_the_constant_in_place(const cursiv::Parser& p) {
  check(p, "valued:", "a == b", "(a equal b)");
  check(p, "valued:", "a IS NOT b", "(a NOTEQUAL b)");
  check(p, "valued:", "a IS\n  NOT b", "(a NOTEQUAL b)");
  check(p, "valued:", "a == b IS NOT c", "((a equal b) NOTEQUAL c)");
  check(p, "valued:", "a <> b ~= c", "((a NOTEQUAL b) NOTEQUAL c)");
  check(p, "valued:", "a = b", "<refused>");
  check(p, "valued:", "a IS b", "<refused>");
}

// The constant `as<V>` names reaches a member outside an infix too.
void as_assigns_its_constant(const cursiv::Parser& p) {
  for (const auto& [text, want] : {std::pair{"stated:SAME", Op::equal},
                                   {"stated:NOT SAME", Op::NOTEQUAL},
                                   {"stated:NOT\n  SAME", Op::NOTEQUAL}}) {
    const cursiv::ParseResult r = p.parse(text, cursiv::kNoCancel);
    const auto* const doc = r.valueAs<ast::Doc>();
    const auto* const coded =
        doc == nullptr ? nullptr : cursiv::ast_cast<ast::Coded>(doc->value);
    CHECK(r.accepted && r.diagnostics.empty() && coded != nullptr);
    if (coded != nullptr) CHECK(coded->op == want);
  }
  const cursiv::ParseResult r = p.parse("stated:SAME SAME", cursiv::kNoCancel);
  CHECK(!r.accepted || !r.diagnostics.empty());
}

// A called data rule stores the value of the alternative it took, as the
// same alternative written in place does, and a rule that only calls it
// passes that value on.
void a_data_rule_passes_its_alternative_value(const cursiv::Parser& p) {
  for (const auto& [text, want] :
       {std::pair{"visible:called public a", Vis::Public},
        {"visible:called protected a", Vis::Protected},
        {"visible:called private a", Vis::Private},
        {"visible:lone protected a", Vis::Protected},
        {"visible:wordy is protected a", Vis::Protected},
        {"visible:region protected a", Vis::Protected},
        {"visible:regioned protected a", Vis::Protected},
        {"visible:tightenedrepeated protected a", Vis::Protected},
        {"visible:regionedtail protected a", Vis::Protected},
        {"visible:scopedchoice public a", Vis::Public},
        {"visible:scopedchoice private a", Vis::Private},
        {"visible:guardedchoice public a", Vis::Public},
        {"visible:guardedchoice private a", Vis::Private},
        {"visible:optionalvalue public a", Vis::Public},
        {"visible:optionalvalue private a", Vis::Private},
        {"visible:optionalvalue a", Vis::Private},
        {"visible:inline public a", Vis::Public},
        {"visible:inline protected a", Vis::Protected},
        {"visible:inline private a", Vis::Private}}) {
    const cursiv::ParseResult r = p.parse(text, cursiv::kNoCancel);
    const auto* const decl = r.valueAs<ast::Decl>();
    CHECK(r.accepted && r.diagnostics.empty() && decl != nullptr);
    if (decl != nullptr) CHECK(decl->vis == want && decl->name == "a");
  }
}

// A token the repair drops in the region, after the value, stays in the tree:
// the member still takes the value, and the deletion is the only diagnostic.
void a_dropped_token_leaves_the_passed_value(const cursiv::Parser& p) {
  for (const std::string_view text :
       {"visible:region protected = a", "visible:regioned protected = a"}) {
    const cursiv::ParseResult r = p.parse(text, cursiv::kNoCancel);
    const auto* const decl = r.valueAs<ast::Decl>();
    CHECK(r.accepted && r.diagnostics.size() == 1 && decl != nullptr);
    if (r.diagnostics.size() == 1) {
      const auto& d = r.diagnostics.front();
      CHECK(d.kind == cursiv::DiagnosticKind::Deleted &&
            text.substr(d.begin, d.end - d.begin) == "=");
    }
    if (decl != nullptr)
      CHECK(decl->vis == Vis::Protected && decl->name == "a");
  }
}

// A condition that ends a region, in a called rule or in place, reads past
// the caller's trivia, as one after the region does, whether it writes or a
// repetition holds it.
void a_condition_ending_a_region_reads_past_the_callers_trivia(
    const cursiv::Parser& p) {
  const auto reads = [&](std::string_view head, const std::string& text) {
    const cursiv::ParseResult r = p.parse(text, cursiv::kNoCancel);
    const auto* const decl = r.valueAs<ast::Decl>();
    CHECK(r.accepted && r.diagnostics.empty() && decl != nullptr);
    if (decl != nullptr)
      CHECK(decl->vis == Vis::Protected && decl->name == "a" &&
            decl->seen == head.starts_with("flagged"));
  };
  for (const std::string_view head :
       {"tight", "tightened", "tightenedrepeated", "tightbefore", "flagged",
        "repeated", "flaggedrepeated"}) {
    const std::string start = "visible:" + std::string(head) + " protected";
    for (const std::string_view gap : {" ", "  ", "\n", " \n "})
      reads(head, start + std::string(gap) + "a");
    const std::string input = start + "a";
    const cursiv::ParseResult r = p.parse(input, cursiv::kNoCancel);
    CHECK(!r.accepted || !r.diagnostics.empty());
  }
  for (const std::string_view head :
       {"region", "regioned", "tight", "tightened", "tightenedrepeated",
        "tightbefore", "flagged", "repeated", "flaggedrepeated"})
    for (const std::string_view gap : {"#", " # "})
      reads(head, "noted:" + std::string(head) + " protected" +
                      std::string(gap) + "a");
}

// A keyword a repair inserts has no row, as a dropped token has none, but the
// state that reads it: the value its alternative names was never written, and
// the member keeps its default.
void an_invented_keyword_leaves_the_member_unwritten(const cursiv::Parser& p) {
  for (const std::string_view text :
       {"visible:wordy protected a", "visible:scopedchoice a",
        "visible:guardedchoice a"}) {
    const cursiv::ParseResult r = p.parse(text, cursiv::kNoCancel);
    const auto* const decl = r.valueAs<ast::Decl>();
    CHECK(r.accepted && r.diagnostics.size() == 1 && decl != nullptr);
    if (r.diagnostics.size() == 1)
      CHECK(r.diagnostics.front().kind == cursiv::DiagnosticKind::Inserted);
    if (decl != nullptr) CHECK(decl->vis == Vis::Private && decl->name == "a");
  }
}

// Each level as it is listed, and every node of the infix a `Recoded`.
void binary_builds_the_class_it_names(const cursiv::Parser& p) {
  check(p, "derived:", "a != b", "(a NOTEQUAL b)");
  check(p, "derived:", "a := b := c", "(a equal (b equal c))");
  check(p, "derived:", "a != b := c != d",
        "((a NOTEQUAL b) equal (c NOTEQUAL d))");
  const cursiv::ParseResult r =
      p.parse("derived:a != b := c", cursiv::kNoCancel);
  const auto* const doc = r.valueAs<ast::Doc>();
  const auto* const top =
      doc == nullptr ? nullptr : cursiv::ast_cast<ast::Recoded>(doc->value);
  CHECK(top != nullptr);
  if (top != nullptr) CHECK(cursiv::ast_cast<ast::Recoded>(top->left));
}

void a_recursive_data_rule_spells_an_operator(const cursiv::Parser& p) {
  check(p, "recursive:", "a + b", "(a + b)");
  check(p, "recursive:", "a ! !+ b", "(a !!+ b)");
  check(p, "recursive:", "a - b !+ c - d", "((a - (b !+ c)) - d)");
  check(p, "recursive:", "a ! b", "<refused>");
}

void a_condition_in_an_operator_reads_the_lengthened_token(
    const cursiv::Parser& p) {
  check(p, "lengthened:", "a - b", "(a - b)");
  check(p, "lengthened:", "a - >b", "(a - b)");
  check(p, "lengthened:", "a -> b", "<refused>");
  check(p, "lengthened:", "a * >b", "(a * b)");
  check(p, "lengthened:", "a * > >b", "(a * b)");
  check(p, "lengthened:", "a * >>b", "<refused>");
  check(p, "lengthened:", "a + b - c * d", "(((a + b) - c) * d)");
}

void each_table_reads_its_own_level(const cursiv::Parser& p) {
  check(p, "tables:", "sum: a + b * c + d", "((a + (b * c)) + d)");
  check(p, "tables:", "type: a + b + c", "(a + (b + c))");
  check(p, "tables:", "type: a | b + c", "(a | (b + c))");
  check(p, "tables:", "type: [a | b] + c", "((a | b) + c)");
  check(p, "tables:", "type: @a + b + c", "((a + b) + c)");
  check(p, "tables:", "type: @a * b | c", "((a * b) | c)");
}

// Each word of a data rule's alternatives gives its constant to the operator
// it spells, as to the member it is assigned to directly.
void an_operator_takes_the_constant_of_its_alternative(
    const cursiv::Parser& p) {
  check(p, "marking:", "/; a / b", "slash (a slash b)");
  check(p, "marking:", "÷; a ÷ b", "divide (a divide b)");
  check(p, "marking:", "/; a ÷ b / c", "slash ((a divide b) slash c)");
  check(p, "marking:", "÷; a + b - c", "divide ((a plus b) minus c)");
  check(p, "marking:", "/; a <= b", "slash (a le b)");
  check(p, "marking:", "/; a > = b", "slash (a ge b)");
  check(p, "marking:", "/; a IS LESS b", "slash (a less b)");
  check(p, "marking:", "/; a IS MORE b", "slash (a more b)");
  check(p, "marking:", "/; a <= b >= c", "<refused>");
  check(p, "marking:", "/; ~a", "slash (neg a)");
  check(p, "marking:", "/; ¬a", "slash (inv a)");
  check(p, "marking:", "/; a!", "slash (a bang)");
  check(p, "marking:", "/; a?", "slash (a query)");
  check(p, "marking:", "÷; ~a! ÷ ¬b?",
        "divide ((neg (a bang)) divide (inv (b query)))");
  check(p, "marking:", "/; a + b / c IS LESS d - e",
        "slash ((a plus (b slash c)) less (d minus e))");
}

// Operators that name their value themselves keep it: a terminal converting
// its whole body, a keyword read as the enumerator it spells and a literal
// given its constant in place.
void an_operator_naming_its_value_keeps_it(const cursiv::Parser& p) {
  check(p, "marking:", "/; a ^ b ** c", "slash (a power (b power c))");
  check(p, "marking:", "/; a MOD b % c", "slash ((a MOD b) REM c)");
  check(p, "marking:", "÷; a MOD b ^ c / d",
        "divide (a MOD ((b power c) slash d))");
}

}  // namespace

void run() {
  const auto parser = toperators::generated::Suite::createParser();
  const cursiv::Parser& p = *parser;
  a_sequence_hands_over_its_parts_joined(p);
  trivia_stands_inside_the_sequence(p);
  a_chain_of_the_sequence_groups_by_the_level(p);
  a_sequence_groups_as_its_level_says(p);
  a_terminal_keeps_its_value(p);
  conditions_around_one_element_keep_its_value(p);
  conditions_stand_inside_the_sequence(p);
  adjacency_holds_inside_the_sequence(p);
  a_region_stays_with_its_sequence(p);
  sequences_sharing_a_first_token_are_told_apart(p);
  a_sequence_is_one_arm_of_a_choice(p);
  as_names_the_constant_in_place(p);
  as_assigns_its_constant(p);
  a_data_rule_passes_its_alternative_value(p);
  a_dropped_token_leaves_the_passed_value(p);
  a_condition_ending_a_region_reads_past_the_callers_trivia(p);
  an_invented_keyword_leaves_the_member_unwritten(p);
  binary_builds_the_class_it_names(p);
  a_recursive_data_rule_spells_an_operator(p);
  a_condition_in_an_operator_reads_the_lengthened_token(p);
  each_table_reads_its_own_level(p);
  an_operator_takes_the_constant_of_its_alternative(p);
  an_operator_naming_its_value_keeps_it(p);
}

}  // namespace infix_operators_cases

namespace nonassoc_cases {

// A chain of two operators of a `nonassoc` level is an error in the document,
// wherever the chain stands among the other levels.

namespace {

std::string spelled(const tnonassoc::ast::Expr& expr) {
  if (const auto* const atom = cursiv::ast_cast<tnonassoc::ast::Atom>(&expr))
    return std::string(atom->name);
  if (const auto* const unary = cursiv::ast_cast<tnonassoc::ast::Unary>(&expr))
    return '(' + unary->op + spelled(*unary->operand) + ')';
  const auto& binary = static_cast<const tnonassoc::ast::Binary&>(expr);
  return '(' + spelled(*binary.left) + std::string(binary.op) +
         spelled(*binary.right) + ')';
}

void check(const cursiv::Parser& parser, std::string_view text,
           std::string_view expected, std::string_view entry = "nonassoc:") {
  const std::string source = std::string(entry) + std::string(text);
  const cursiv::ParseResult r = parser.parse(source, cursiv::kNoCancel);
  const auto* const doc = r.valueAs<tnonassoc::ast::Document>();
  const bool whole = r.accepted && r.diagnostics.empty() && doc && doc->value;
  std::string got = whole ? spelled(*doc->value) : "<refused>";
  if (whole && doc->next) got += ' ' + spelled(*doc->next);
  same_text(source, got, expected);
}

void one_operator_of_the_level_reads(const cursiv::Parser& parser) {
  check(parser, "a <~ b", "(a<~b)");
  check(parser, "a >~ b", "(a>~b)");
  check(parser, "a +~ b <~ c *~ d", "((a+~b)<~(c*~d))");
}

void a_chain_of_the_level_is_refused(const cursiv::Parser& parser) {
  check(parser, "a <~ b <~ c", "<refused>");
  check(parser, "a <~ b >~ c", "<refused>");
  check(parser, "a >~ b >~ c", "<refused>");
  check(parser, "a +~ b <~ c <~ d", "<refused>");
  check(parser, "a <~ b *~ c <~ d", "<refused>");
}

void a_chain_behind_a_looser_operator_is_refused(const cursiv::Parser& parser) {
  check(parser, "a &~ b <~ c <~ d", "<refused>");
  check(parser, "a <~ b &~ c <~ d", "((a<~b)&~(c<~d))");
  check(parser, "a <~ b &~ c &~ d", "(((a<~b)&~c)&~d)");
}

void parentheses_group_the_chain(const cursiv::Parser& parser) {
  check(parser, "(a <~ b) <~ c", "((a<~b)<~c)");
  check(parser, "a <~ (b <~ c)", "(a<~(b<~c))");
}

void a_chain_of_a_rule_of_one_level_is_refused(const cursiv::Parser& parser) {
  check(parser, "a <~ b", "(a<~b)", "alone:");
  check(parser, "a <~ b <~ c", "<refused>", "alone:");
}

void an_operator_that_may_begin_with_nothing_groups(
    const cursiv::Parser& parser) {
  check(parser, "a -~ b", "(a-~b)", "led:");
  check(parser, "a -~ b -~ c", "((a-~b)-~c)", "led:");
  check(parser, "a -~ b -~ c -~ d", "(((a-~b)-~c)-~d)", "led:");
}

void a_keyword_spelled_as_the_operator_keeps_the_chain_refused(
    const cursiv::Parser& parser) {
  check(parser, "a %~ b", "(a%~b)", "twin:");
  check(parser, "a %~ b %~ c", "<refused>", "twin:");
  check(parser, "@~ a %~ @~", "a", "twin:");
  check(parser, "@~ a %~ b %~ @~", "(a%~b)", "twin:");
  check(parser, "@~ a %~ b %~ c %~ @~", "<refused>", "twin:");
  check(parser, "a UP b", "(aUPb)", "matched:");
  check(parser, "a UP b UP c", "<refused>", "matched:");
  check(parser, "@~ a UP @~", "a", "matched:");
  check(parser, "@~ a UP b UP @~", "(aUPb)", "matched:");
  check(parser, "@~ a UP b UP c UP @~", "<refused>", "matched:");
}

void levels_that_share_a_spelling_are_told_apart(const cursiv::Parser& parser) {
  check(parser, "-~b-~b", "((-~b)-~b)", "dashes:");
  check(parser, "(-~b-~b)", "((-~b)-~b)", "dashes:");
}

void a_node_finishes_where_the_gap_of_its_operator_fails(
    const cursiv::Parser& parser) {
  check(parser, "a -~ b", "(a-~b)", "spaced:");
  check(parser, "a -~ b-~c", "(a-~b) (-~c)", "spaced:");
  check(parser, "a -~ b -~ c", "<refused>", "spaced:");
  check(parser, "a -~ b", "(a-~b)", "eithergap:");
  check(parser, "a -~ b -~ c", "<refused>", "eithergap:");
  check(parser, "a-~b-~c", "<refused>", "eithergap:");
  check(parser, "a -~ b", "(a-~b)", "touching:");
  check(parser, "a-~<b-~<c", "((a-~<b)-~<c)", "touching:");
  check(parser, "a -~ b -~ c", "<refused>", "touching:");
  check(parser, "a-~b-~c", "((a-~b)-~c)", "reread:");
  check(parser, "a+~b -~c", "(a+~b) (-~c)", "reread:");
  check(parser, "a-~<b -~c", "(a-~<b) (-~c)", "reread:");
}

void an_operator_that_begins_a_quote_keeps_its_level(
    const cursiv::Parser& parser) {
  check(parser, "a -~ b %~ c %~ d;", "(a-~((b%~c)%~d))", "quoting:");
  check(parser, "a -~ b %~ c %~ d", "(a-~((b%~c)%~d))", "quoting:");
  check(parser, "a %~ b %~ c", "((a%~b)%~c)", "quoting:");
  check(parser, "a -~ b\n%~ c %~", "(a-~b) %~ c %~", "quoting:");
}

void two_rules_with_the_same_operators_group_alike(
    const cursiv::Parser& parser) {
  for (const std::string rule : {"", "@~ "}) {
    check(parser, rule + "a <~<~ b <~<~ c", "((a<~<~b)<~<~c)", "doubled:");
    check(parser, rule + "a <~>~ b <~>~ c", "((a<~>~b)<~>~c)", "doubled:");
    check(parser, rule + "a <~>~ b <~<~ c", "(a<~>~(b<~<~c))", "doubled:");
    check(parser, rule + "a >~<~ b", "(a>~<~b)", "doubled:");
    check(parser, rule + "a >~<~ b >~>~ c", "<refused>", "doubled:");
  }
}

using Offers = std::vector<std::string>;

void offers(const cursiv::Parser& parser, std::string_view text, std::size_t at,
            const Offers& expected) {
  const std::string source = "nonassoc:" + std::string(text);
  const Offers got = caret_offers::offered(
      parser, source, static_cast<cursiv::TextOffset>(9 + at));
  if (got != expected)
    std::printf("  caret %zu of %.*s offered a wrong set\n", at,
                static_cast<int>(text.size()), text.data());
  CHECK(got == expected);
}

void the_first_written_operator_wins(const cursiv::Parser& parser) {
  check(parser, "~~~~~a", "(~~(~~~a))", "twofirst:");
  check(parser, "~~~~~~a", "(~~(~~(~~a)))", "twofirst:");
  check(parser, "~~~~~a", "(~~~(~~a))", "threefirst:");
  check(parser, "~~~~~~a", "(~~~(~~~a))", "threefirst:");
  check(parser, "~a", "(~a)", "copies:");
  check(parser, "~~~a", "(~(~(~a)))", "copies:");
  check(parser, "~~~~~a", "(~~~~~a)", "runfirst:");
}

// Behind an operand that ends a chain of the level, a caret is offered no
// operator of the level: only a looser or a tighter one goes on.
void a_caret_offers_no_chain(const cursiv::Parser& parser) {
  const Offers apart{"&~", "*~", "+~"};
  for (const std::string_view text :
       {"a <~ b", "a <~ b *~ c", "a <~ (b)", "a &~ b <~ c"})
    offers(parser, text, text.size(), apart);
  offers(parser, "a &~ b", 6, {"&~", "*~", "+~", "<~", ">~"});
  offers(parser, "(a <~ b", 7, {"&~", ")", "*~", "+~"});
  offers(parser, "a <~ (b", 7, {"&~", ")", "*~", "+~", "<~", ">~"});
}

// Text a repair dropped after a token it inserted is stepped over: a caret
// in it is offered what the caret before it is.
void a_caret_in_dropped_text_reads_from_before_it(
    const cursiv::Parser& parser) {
  for (const std::size_t at : {0u, 5u, 6u})
    offers(parser, "SAME(~", at, {"(", "ID"});
}

}  // namespace

void run() {
  const auto suite = toperators::generated::Suite::createParser();
  an_operator_that_begins_a_quote_keeps_its_level(*suite);
  two_rules_with_the_same_operators_group_alike(*suite);
  const cursiv::Parser& parser = *suite;
  one_operator_of_the_level_reads(parser);
  a_chain_of_the_level_is_refused(parser);
  a_chain_behind_a_looser_operator_is_refused(parser);
  parentheses_group_the_chain(parser);
  a_chain_of_a_rule_of_one_level_is_refused(parser);
  an_operator_that_may_begin_with_nothing_groups(parser);
  a_keyword_spelled_as_the_operator_keeps_the_chain_refused(parser);
  levels_that_share_a_spelling_are_told_apart(parser);
  a_node_finishes_where_the_gap_of_its_operator_fails(parser);
  the_first_written_operator_wins(parser);
  a_caret_offers_no_chain(parser);
  a_caret_in_dropped_text_reads_from_before_it(parser);
}

}  // namespace nonassoc_cases

namespace election_loop_cases {

namespace {

using namespace telectionloop;

std::string expression(const Expression* node) {
  CHECK(node != nullptr);
  if (node == nullptr) return "?";
  if (cursiv::ast_cast<Atom>(node)) return "a";
  if (const auto* n = cursiv::ast_cast<Binary>(node))
    return "(" + expression(n->left) + std::string(n->op) +
           expression(n->right) + ")";
  if (const auto* n = cursiv::ast_cast<Function>(node))
    return "fn(" + expression(n->body) + ")";
  if (const auto* n = cursiv::ast_cast<Include>(node))
    return "include(" + expression(n->body) + ")";
  if (const auto* n = cursiv::ast_cast<Cast>(node))
    return "cast(" + expression(n->body) + ")";
  if (const auto* n = cursiv::ast_cast<Rc>(node)) return n->extra ? "xy" : "x";
  if (const auto* n = cursiv::ast_cast<Ns>(node))
    return "ns(" + expression(n->child) + ")";
  if (const auto* n = cursiv::ast_cast<Wild>(node)) return n->star ? "b*" : "b";
  CHECK(false);
  return "?";
}

std::string statement(const Statement* node) {
  if (node == nullptr) return "_";
  if (cursiv::ast_cast<Leaf>(node)) return "x";
  if (const auto* n = cursiv::ast_cast<If>(node))
    return "if(" + statement(n->then) + "," + statement(n->other) + ")";
  CHECK(false);
  return "?";
}

std::string shape(const cursiv::AstNode* root) {
  if (const auto* n = cursiv::ast_cast<ExpressionDocument>(root))
    return expression(n->value);
  if (const auto* n = cursiv::ast_cast<StatementDocument>(root)) {
    std::string out = "[";
    for (const Statement* item : n->items) {
      if (out.size() != 1) out += ',';
      out += statement(item);
    }
    return out + ']';
  }
  CHECK(false);
  return "?";
}

void agree(std::string_view prefix,
           std::initializer_list<std::pair<std::string_view, std::string_view>>
               cases) {
  namespace gen = toperators::generated;
  const auto parser = gen::Suite::createParser();
  const auto ast = gen::Suite::createAstReflection();
  for (const auto& [text, want] : cases) {
    const std::string source =
        "election:" + std::string(prefix) + std::string(text);
    const auto result = parser->parse(source, cursiv::kNoCancel);
    CHECK(result.accepted && result.diagnostics.empty() && result.value);
    if (!result.value) continue;
    same_text(source, shape(result.value), want);
    check_tree(*ast, result.cst(), *result.value, nullptr);
  }
}

}  // namespace

void run() {
  agree("", {{"x", "x"}, {"x y", "ns(x)"}, {"x y y", "ns(xy)"}});
  agree("direct:", {{"a+a+a", "((a+a)+a)"},
                    {"a+a+a+a", "(((a+a)+a)+a)"},
                    {"(a+a)+a", "((a+a)+a)"},
                    {"a+(a+a)", "(a+(a+a))"},
                    {"fn=>a+a", "fn((a+a))"},
                    {"fn=>a+a+a", "fn(((a+a)+a))"},
                    {"a+fn=>a+a", "(a+fn((a+a)))"},
                    {"include a+a", "include((a+a))"},
                    {"a+include a+a", "(a+include((a+a)))"},
                    {"cast a+a", "cast((a+a))"},
                    {"a+cast a+a", "(a+cast((a+a)))"}});
  agree("multi:", {{"a+a*a", "(a+(a*a))"},
                   {"a*a+a", "((a*a)+a)"},
                   {"a*a*a*a", "(((a*a)*a)*a)"},
                   {"a+a+a+a", "(((a+a)+a)+a)"},
                   {"(a+a)*a", "((a+a)*a)"},
                   {"a*(a+a)", "(a*(a+a))"},
                   {"fn=>a*a+a", "fn(((a*a)+a))"},
                   {"a*fn=>a+a", "(a*fn((a+a)))"},
                   {"include a*a+a", "include(((a*a)+a))"},
                   {"a*include a+a", "(a*include((a+a)))"},
                   {"cast a*a+a", "cast(((a*a)+a))"},
                   {"a*cast a+a", "(a*cast((a+a)))"}});
  agree("operand:", {{"a+(a)", "(a+a)"},
                     {"a + (a) + a", "((a+a)+a)"},
                     {"a+(a+(a))", "(a+(a+a))"},
                     {"a+(a)*a", "(a+(a*a))"},
                     {"a+(a)!", "(a+include(a))"},
                     {"a*(a)", "(a*a)"},
                     {"a(a)", "fn(a)"},
                     {"b*", "b*"},
                     {"b*a", "(b*a)"},
                     {"b*+a", "(b*+a)"},
                     {"b* + a!", "(b*+include(a))"},
                     {"+a", "cast(a)"}});
  agree("fold:", {{"a,(a)", "(a,a)"},
                  {"a,(a),(a)", "((a,a),a)"},
                  {"a,(a)!", "include(fn(a))"},
                  {"a,(a,(a))", "(a,fn(a))"}});
  agree("statement:",
        {{"if c then if c then x else x", "[if(if(x,x),_)]"},
         {"if c then if c then x else x else x", "[if(if(x,x),x)]"}});
  agree("loop:",
        {{"if c then if c then x else x", "[if(if(x,x),_)]"},
         {"if c then if c then x else x x", "[if(if(x,x),_),x]"},
         {"x if c then if c then x else x", "[x,if(if(x,x),_)]"},
         {"if c then if c then x else x else x x", "[if(if(x,x),x),x]"}});
}

}  // namespace election_loop_cases

namespace unary_level_cases {

// Prefix and postfix levels in one table: groupings, the operands a prefix
// begins and a postfix ends, the class each level builds, the value its
// operator writes, and where a line break ends an operand.

namespace {

using namespace tunary;

std::string_view step_name(Step step) {
  return step == Step::inc ? "++" : step == Step::dec ? "--" : "!";
}

std::string spelled(const ast::Expr& expr);

std::string joined(const auto& items, std::string_view separator) {
  std::string out;
  for (const ast::Expr* const item : items) {
    if (!out.empty()) out += separator;
    out += spelled(*item);
  }
  return out;
}

std::string spelled(const ast::Expr& expr) {
  if (const auto* const name = cursiv::ast_cast<ast::Name>(&expr))
    return std::string(name->name);
  if (const auto* const block = cursiv::ast_cast<ast::Block>(&expr)) {
    const bool braced = cursiv::ast_cast<ast::Braced>(&expr) != nullptr;
    return (braced ? '{' : '[') + joined(block->items, braced ? " ; " : " ") +
           (braced ? '}' : ']');
  }
  if (const auto* const unary = cursiv::ast_cast<ast::Unary>(&expr))
    return '(' + std::string(unary->op) + spelled(*unary->operand) + ')';
  if (const auto* const no = cursiv::ast_cast<ast::Not>(&expr))
    return '(' + std::string(no->word) + ' ' + spelled(*no->body) + ')';
  if (const auto* const post = cursiv::ast_cast<ast::Postfix>(&expr))
    return '(' + spelled(*post->operand) + std::string(step_name(post->op)) +
           ')';
  if (const auto* const wrapped = cursiv::ast_cast<ast::Wrapped>(&expr))
    return '[' + spelled(*wrapped->value) + "?]";
  const auto& binary = static_cast<const ast::Binary&>(expr);
  return '(' + spelled(*binary.left) + ' ' + std::string(binary.op) + ' ' +
         spelled(*binary.right) + ')';
}

// The one expression of a text, or its statements.
std::string spelled(const cursiv::ParseResult& r) {
  if (const auto* const lines = r.valueAs<ast::Lines>())
    return joined(lines->items, " ; ");
  const auto* const doc = r.valueAs<ast::Doc>();
  return doc != nullptr && doc->value != nullptr ? spelled(*doc->value) : "?";
}

const ast::Expr* value(const cursiv::ParseResult& r) {
  const auto* const doc = r.valueAs<ast::Doc>();
  if (!r.accepted || !r.diagnostics.empty() || doc == nullptr) return nullptr;
  return doc->value;
}

void check(const cursiv::Parser& parser, std::string_view tag,
           std::string_view text, std::string_view expected) {
  const std::string source = std::string(tag) + std::string(text);
  const cursiv::ParseResult r = parser.parse(source, cursiv::kNoCancel);
  const bool whole =
      r.accepted && r.diagnostics.empty() && !r.cst().recovered();
  same_text(source, whole ? spelled(r) : "<refused>", expected);
}

void a_prefix_binds_what_is_tighter(const cursiv::Parser& p) {
  check(p, "unary:", "-a * b", "((-a) * b)");
  check(p, "unary:", "a * -b", "(a * (-b))");
  check(p, "unary:", "- -a", "(-(-a))");
  check(p, "unary:", "!-a", "(!(-a))");
  check(p, "unary:", "a - -b", "(a - (-b))");
  check(p, "unary:", "NOT a < b AND c", "((NOT (a < b)) AND c)");
  check(p, "unary:", "NOT NOT a", "(NOT (NOT a))");
  check(p, "unary:", "~NOT a", "(~NOT a)");
  check(p, "unary:", "NOT a OR b", "((NOT a) OR b)");
}

void a_postfix_binds_what_is_tighter(const cursiv::Parser& p) {
  check(p, "unary:", "-a++", "(-(a++))");
  check(p, "unary:", "a++ * b", "((a++) * b)");
  check(p, "unary:", "a * b--", "(a * (b--))");
  check(p, "unary:", "a++ ++", "((a++)++)");
  check(p, "members:", "a & b!", "((a & b)!)");
  check(p, "members:", "~a!", "((~a)!)");
  check(p, "members:", "a!!", "((a!)!)");
}

// A prefix begins any operand, whatever binds on its left: its own level
// only tells how far its operand reads.
void a_prefix_begins_any_operand(const cursiv::Parser& p) {
  check(p, "unary:", "a < NOT b", "(a < (NOT b))");
  check(p, "unary:", "a * NOT b", "(a * (NOT b))");
  check(p, "unary:", "a * NOT b < c", "(a * (NOT (b < c)))");
  check(p, "unary:", "a < NOT b AND c", "((a < (NOT b)) AND c)");
  check(p, "unary:", "a + NOT -b", "(a + (NOT (-b)))");
  check(p, "unary:", "a < (NOT b)", "(a < (NOT b))");
}

// Where a token begins a prefix operator and the primary, the operator reads.
void a_prefix_reads_before_the_primary(const cursiv::Parser& p) {
  check(p, "signs:", "-a", "(-a)");
  check(p, "signs:", "-a * b", "((-a) * b)");
  check(p, "signs:", "a * -b", "(a * (-b))");
  check(p, "signs:", "- -a", "(-(-a))");
}

// A rule writes the left operand that a table of a prefix level alone leaves.
void a_prefix_table_leaves_its_left_operand(const cursiv::Parser& p) {
  const auto parsed = p.parse("adopted:-x<y", cursiv::kNoCancel);
  const auto* const v = cursiv::ast_cast<ast::Binary>(value(parsed));
  CHECK(v != nullptr && v->op == "-" && v->right != nullptr &&
        v->left != nullptr);
  const auto same = p.parse("adopted:!x", cursiv::kNoCancel);
  const auto* const w = cursiv::ast_cast<ast::Binary>(value(same));
  CHECK(w != nullptr && w->op == "!" && w->right != nullptr);
}

// A postfix ends any operand, whatever binds on its right: its own level
// only tells how far back its operand reads.
void a_postfix_ends_any_operand(const cursiv::Parser& p) {
  check(p, "members:", "a! & b", "((a!) & b)");
  check(p, "members:", "a! & b!", "(((a!) & b)!)");
  check(p, "members:", "~a! & b", "(((~a)!) & b)");
}

// A level that groups nothing refuses a chain.
void what_a_level_refuses(const cursiv::Parser& p) {
  check(p, "unary:", "a < b < c", "<refused>");
}

void a_level_builds_its_own_class(const cursiv::Parser& p) {
  const std::string text = "unary:-a++ * b AND NOT c";
  const cursiv::ParseResult r = p.parse(text, cursiv::kNoCancel);
  const auto* const top = cursiv::ast_cast<ast::Binary>(value(r));
  const auto* const times =
      top == nullptr ? nullptr : cursiv::ast_cast<ast::Binary>(top->left);
  CHECK(times != nullptr && times->op == "*");
  if (times == nullptr) return;
  // The class form builds the class it names, though a base declares the
  // members; the member form the class declaring them.
  const auto* const sign = cursiv::ast_cast<ast::Signed>(times->left);
  CHECK(sign != nullptr && sign->op == "-");
  const auto* const step =
      sign == nullptr ? nullptr : cursiv::ast_cast<ast::Postfix>(sign->operand);
  CHECK(step != nullptr && step->op == Step::inc);
  const auto* const no = cursiv::ast_cast<ast::Not>(top->right);
  CHECK(no != nullptr && no->word == "NOT");
  const cursiv::ParseResult m = p.parse("members:~a!", cursiv::kNoCancel);
  const auto* const bang = cursiv::ast_cast<ast::Postfix>(value(m));
  CHECK(bang != nullptr && bang->op == Step::bang);
  const auto* const tilde =
      bang == nullptr ? nullptr : cursiv::ast_cast<ast::Unary>(bang->operand);
  CHECK(tilde != nullptr && cursiv::ast_cast<ast::Signed>(tilde) == nullptr);
  const cursiv::ParseResult d = p.parse("unary:a--", cursiv::kNoCancel);
  const auto* const dec = cursiv::ast_cast<ast::Postfix>(value(d));
  CHECK(dec != nullptr && dec->op == Step::dec);
}

// A table its primary reaches at its left edge reads the same groupings.
void a_cyclic_table_reads_its_levels(const cursiv::Parser& p) {
  check(p, "cyclic:", "-a * b", "((-a) * b)");
  check(p, "cyclic:", "a * -b", "(a * (-b))");
  check(p, "cyclic:", "-a++", "(-(a++))");
  check(p, "cyclic:", "a++ * b", "((a++) * b)");
  check(p, "cyclic:", "a?", "[a?]");
  // A looser prefix begins the right operand of a tighter operator.
  check(p, "cyclic:", "a ** -b", "(a ** (-b))");
  check(p, "cyclic:", "a ** -b * c", "((a ** (-b)) * c)");
  check(p, "cyclic:", "-a ** b", "(-(a ** b))");
  check(p, "cyclic:", "a ** b ** c", "(a ** (b ** c))");
}

// A newline ends a statement where a reading takes it as a token, and is
// trivia to a reading its operand ended before it.
void a_newline_ends_what_reads_it(const cursiv::Parser& p) {
  const std::pair<std::string_view, std::size_t> cases[] = {
      {"lines:x\n[y]", 2},
      {"lines:[]\n[y]\nz", 3},
      {"lines:x[y]", 1},
      {"lines:x\n.y", 1},
      {"lines:x\n?: y", 1},
      {"lines:when\nb -> a\nelse -> a\nend", 1},
      {"lines:when\nelse -> a = b\nend\nx", 2},
      // A blank in front of the newline changes nothing.
      {"lines:x \n[y]", 2},
      {"lines:x \n.y", 1},
      {"lines:when\nb -> a\nelse -> a \nend", 1},
      {"lines:when\nb \n-> a\nend", 1},
      {"heads:h\n", 1},
      {"heads:h []-\n", 1},
      {"heads:h\n[]-\n", 2},
      {"heads:h \n[]-\n", 2},
      // A bracket that opens operators of one level or two mutes line ends.
      {"indexed:x[a]\ny[b!]", 2},
      {"indexed:x[a\n]\ny[b!\n]", 2},
      {"indexed:once x[a\n]", 1},
  };
  for (const auto& [text, statements] : cases) {
    const cursiv::ParseResult r = p.parse(text, cursiv::kNoCancel);
    const auto* const lines = r.valueAs<ast::Lines>();
    const bool whole = clean(r) && !r.cst().recovered() && lines != nullptr;
    same_text(text, whole ? std::to_string(lines->items.size()) : "<refused>",
              std::to_string(statements));
  }
}

// Operators of two levels that may open a line group as their levels tell.
void levels_that_open_a_line_group(const cursiv::Parser& p) {
  check(p, "logic:", "a\n&& b\n|| d\n|| e", "(((a && b) || d) || e)");
  check(p, "logic:", "a\n|| b\n&& d\n|| e", "((a || (b && d)) || e)");
  check(p, "logic:", "a || b && d", "(a || (b && d))");
  check(p, "logic:", "a\n\n|| b\n\n&& d", "(a || (b && d))");
  check(p, "logic:", "a && b\nd || e", "(a && b) ; (d || e)");
  check(p, "logic:", "a\nb", "a ; b");
  // A comment's line end is a line end: to the operators too.
  check(p, "logic:", "a /* c\n */ && b", "(a && b)");
  check(p, "logic:", "a /* c\n */ b", "a ; b");
  // Inside a bracket, the line end is a blank to each level.
  check(p, "muted:", "a\n&& b\n|| c", "((a && b) || c)");
  check(p, "muted:", "[a || b]", "a ; b");
  check(p, "muted:", "[a\n|| b]", "a ; b");
}

// An operator that opens or closes an indentation keeps its level.
void indented_operators_keep_their_level(const cursiv::Parser& p) {
  check(p, "indented:", "one:x\n  a\n", "(x++)");
  check(p, "indented:", "one:x\n  b\n", "(x--)");
  check(p, "indented:", "one:x\n  a\n  b\n", "<refused>");
  check(p, "indented:", "apart:\n  x\n  *y\n    a\n", "(x * (y++))");
  check(p, "indented:", "apart:\n  x\n  *y\n  ++", "(x * (y++))");
  check(p, "indented:", "apart:\n  x\n  *y\nb\n  z\n", "((x * y) - z)");
  check(p, "indented:", "apart:\n  x\nb\n  y\n  *z\n", "(x - (y * z))");
  check(p, "indented:", "apart:\n  x\nb\n  y\nb\n  z\n", "((x - y) - z)");
}

// A line that opens with an operator a looser level's node would give its
// operand to begins a statement.
void a_line_ends_what_its_operators_leave(const cursiv::Parser& p) {
  // The guard written in the operator's rule, or in a rule that one calls,
  // alone or as one of two alternatives.
  for (const std::string_view section :
       {"gapped:", "factored:", "either:", "eitherrule:"}) {
    check(p, section, "a < b\n-c", "(a < b) ; (-c)");
    check(p, section, "a < b - c", "(a < (b - c))");
    check(p, section, "a < b\n-c * d", "(a < b) ; ((-c) * d)");
    check(p, section, "a * b\n-c", "(a * b) ; (-c)");
    check(p, section, "a < b -\nc", "(a < (b - c))");
    check(p, section, "a < b\n* c", "<refused>");
  }
  // Where the second alternative holds, a blank before the line end, the
  // operator reads on.
  check(p, "either:", "a < b \n-c", "(a < (b - c))");
  check(p, "eitherrule:", "a < b \n-c", "(a < (b - c))");
}

// An operator that may begin in several ways begins where the tests of one
// hold; a node ends before it where those of none do.
void an_operator_begins_in_any_of_its_ways(const cursiv::Parser& p) {
  check(p, "ways:", "a < b - c", "(a < (b - c))");
  check(p, "ways:", "a < b \n- c", "(a < (b - c))");
  check(p, "ways:", "a < b\n- c", "(a < b) ; (-c)");
  check(p, "ways:", "a < b ~~ c", "(a < (b ~~ c))");
  check(p, "ways:", "a < b\n~ c", "(a < b) ; (~c)");
  check(p, "ways:", "a < b*c", "(a < (b * c))");
  check(p, "ways:", "a < b *> c", "(a < (b *> c))");
  check(p, "ways:", "a < b*> c", "<refused>");
  check(p, "ways:", "a < b \n* c", "(a < b) ; (*c)");
  check(p, "ways:", "a < b / c", "(a < (b / c))");
  check(p, "ways:", "a < b!/c", "(a < (b !/ c))");
  check(p, "ways:", "a < b\n/c", "(a < b) ; (/c)");
  check(p, "ways:", "a < b%c", "(a < (b % c))");
  check(p, "ways:", "a < b \n%% c", "(a < (b %% c))");
  check(p, "ways:", "a < b\n%= c", "(a < b) ; (%=c)");
  check(p, "ways:", "a | b < c\n% d", "(a | (b < c)) ; (%d)");
}

// Where the operators of several levels begin alike, a node ends before the
// token they share where none of them begins.
void a_line_ends_what_operators_that_begin_alike_leave(
    const cursiv::Parser& p) {
  check(p, "shifted:", "a + b >> c", "(a + (b >> c))");
  check(p, "shifted:", "a + b > c", "((a + b) > c)");
  check(p, "shifted:", "a | b > c", "(a | (b > c))");
  check(p, "shifted:", "a | b >= c", "(a | (b >= c))");
  check(p, "shifted:", "a > b > c", "<refused>");
  check(p, "shifted:", "a + b\n> c", "(a + b) ; (>c)");
  check(p, "shifted:", "a >= b\n> c", "(a >= b) ; (>c)");
  check(p, "shifted:", "a | b\n> c", "(a | b) ; (>c)");
  check(p, "shifted:", "a > b\n> c", "(a > b) ; (>c)");
}

// An operator two gap tests guard leaves its left operand to the looser
// node wherever one of them fails.
void an_operator_guarded_twice_ends_where_one_fails(const cursiv::Parser& p) {
  check(p, "spaced:", "a * b -c", "(a * (b - c))");
  check(p, "spaced:", "a * b \n -c", "(a * b) ; (-c)");
  check(p, "spaced:", "a * b\n-c", "(a * b) ; (-c)");
  check(p, "spaced:", "a * b-c", "<refused>");
}

// Whatever condition guards an operator, a node ends before its first token
// where it does not begin, and gives way to it where it does.
void a_node_ends_where_an_operator_does_not_begin(const cursiv::Parser& p) {
  check(p, "compound:", "a % = c", "(a %= c)");
  check(p, "compound:", "a + b % = c", "((a + b) %= c)");
  check(p, "compound:", "a < b % = c + d", "((a < b) %= (c + d))");
  check(p, "compound:", "a + b % c % = d", "((a + (b % c)) %= d)");
  check(p, "compound:", "a + b % c", "(a + (b % c))");
  check(p, "compound:", "a < b < = c", "((a < b) <= c)");
  check(p, "compound:", "a < b < c", "<refused>");
  check(p, "compound:", "a + b - = c", "((a + b) -= c)");
  check(p, "compound:", "a + b\n- c", "(a + b) ; (-c)");
  check(p, "compound:", "a + b !! - c", "(a + (b !!- c))");
  check(p, "compound:", "a + b mod c", "(a + (b mod c))");
  check(p, "compound:", "a + b c", "[(a + b) c]");
}

// A sign between blanks goes on with the statement, which has one operator at
// most; any other sign begins the next statement.
void an_operator_between_blanks_reads_on(const cursiv::Parser& p) {
  check(p, "between:", "a + b", "(a + b)");
  check(p, "between:", "a\n + b", "(a + b)");
  check(p, "between:", "a\n+b", "a ; (+b)");
  check(p, "between:", "a\n + b\n + c\nd", "(a + b) ; (+c) ; d");
}

// The order of a statement's rules and the order inside brackets each hold
// where they are written, for the same tokens.
void each_place_keeps_the_order_of_its_rules(const cursiv::Parser& p) {
  check(p, "declared:", "a<b> c;", "[[a b] c]");
  check(p, "declared:", "(a<b> c);", "((a < b) > c)");
  check(p, "declared:", "a<b; (a<b> c); a<b> c;",
        "(a < b) ; ((a < b) > c) ; [[a b] c]");
}

// A token that only follows an implied `;` is read where the text may leave the
// `;` out: elsewhere the operator it starts with is read.
void a_token_behind_an_implied_one_leaves_the_operator(
    const cursiv::Parser& p) {
  check(p, "spaced:", "a * b * c", "((a * b) * c)");
  check(p, "spaced:", "*a* * b", "(*a* * b)");
  check(p, "spaced:", "a\n* b *", "a ; * b *");
  check(p, "spaced:", "a; * b *", "a ; * b *");
  check(p, "unassigned:", "a % b % c", "((a % b) % c)");
  check(p, "unassigned:", "a %b% c", "((a % b) % c)");
  check(p, "unassigned:", "a\n% b %", "a ; % b %");
  check(p, "unassigned:", "a\n% b %\nc", "a ; % b % ; c");
  check(p, "tagged:", "a in'b'", "[a 'b']");
  check(p, "tagged:", "a of'b'", "[a 'b']");
  check(p, "tagged:", "a\nin'b'\nof'c'", "[a] ; [in'b'] ; [of'c']");
}

// Text that neither an operator nor a word may read there is refused once each
// was tried.
void a_word_refused_is_not_read_again(const cursiv::Parser& p) {
  check(p, "numbered:", "a1 in b", "(a1 in b)");
  check(p, "numbered:", "a\nin", "a ; in");
  check(p, "numbered:", "=a a1", "[a a1]");
  check(p, "numbered:", "a1in", "<refused>");
  check(p, "numbered:", "a1in b", "<refused>");
  check(p, "worded:", "a\nb", "[[a] b]");
  check(p, "worded:", "a\nin", "[[a] in]");
  check(p, "worded:", "a in b", "(a in b)");
}

// A comment whose start an operator refused changes nothing for what follows.
void a_comment_a_label_could_begin_ends_a_statement(const cursiv::Parser& p) {
  check(p, "labelled:", "a#x\nb", "(a #x b)");
  check(p, "labelled:", "a # x\nb", "a ; b");
  check(p, "labelled:", "a #x\nb", "a ; b");
  check(p, "labelled:", "a #x\nb#y\nc #z\n#u\nd", "a ; (b #y c) ; d");
  check(p, "labels:", "\n  a\n  b", "a ; b");
  check(p, "labels:", "\n  a #x", "a");
  check(p, "labels:", "\n  a #x\n  b # y", "a ; b");
}

// Inside `[`, line ends are blanks, to the line's terminal and to a test of
// the gap alike; inside a `{` they count again, until its `}`.
void a_block_brings_line_ends_back(const cursiv::Parser& p) {
  check(p, "lines:", "[a {b\nc} d]", "[a {b ; c} d]");
  check(p, "lines:", "[{b\n[c\nd]\n}]", "[{b ; [c d]}]");
  check(p, "lines:", "[{a\n} b\nc]", "[{a} b c]");
  check(p, "lines:", "{a\nb}\nc", "{a ; b} ; c");
  check(p, "lines:", "[a {b c} d]", "<refused>");
  // A line end inside a comment the grammar names ends a line too.
  check(p, "lines:", "a /* c\n */ b", "a ; b");
  check(p, "lines:", "{a /* c\n */ b}", "{a ; b}");
  check(p, "lines:", "[a /* c\n */ b]", "[a b]");
  check(p, "lines:", "a /* c\n */\nb", "a ; b");
  check(p, "lines:", "a /* c */ .b", "(a . b)");
  check(p, "lines:", "a /* c\n */ .b", "(a . b)");
  check(p, "glued:", "a\nbc", "a ; c");
  check(p, "glued:", "a/*\n*/b", "<refused>");
  check(p, "glued:", "a\n.b", "a ; b");
  check(p, "glued:", "a /*\n*/ .b", "<refused>");
  // Where both arms read the text, the first is taken.
  check(p, "told:", "x c", "{} ; x ; c");
  check(p, "told:", "x\nc", "[] ; x ; c");
  check(p, "told:", "x /*\n*/ c", "[] ; x ; c");
  check(p, "ended:", "a\n<b\n", "(a < b)");
  check(p, "ended:", "a+b\n<c\n", "(a + (b < c))");
  check(p, "ended:", "a<b\n<c\n", "<refused>");
  check(p, "ended:", "a<b\nc\n", "(a < b) ; c");
  check(p, "ended:", "if a<b\n;else c\nd\n", "((a < b) ; c) ; d");
  check(p, "gapped:", "[a\n- b]", "[(a - b)]");
  check(p, "gapped:", "[a\n< b]\n-c", "[(a < b)] ; (-c)");
  check(p, "gapped:", "{a\n-b\n}", "{a ; (-b)}");
  check(p, "gapped:", "[{a\n-b\n}\n- c]", "[({a ; (-b)} - c)]");
  check(p, "gapped:", "{[a\n-b]\n-c\n}", "{[(a - b)] ; (-c)}");
}

// Blocks the text leaves open are closed by their `}` alone: a statement ends
// before a `}` without a `;`.
void blocks_left_open_close_without_a_semicolon(const cursiv::Parser& p) {
  const cursiv::ParseResult r = p.parse("gapped:{a\n{b", cursiv::kNoCancel);
  CHECK(r.accepted && spelled(r) == "{a ; {b}}" && r.diagnostics.size() == 1);
  if (r.diagnostics.size() == 1) {
    const auto spellings = p.getGrammar().terminalSpellings(
        static_cast<std::uint16_t>(r.diagnostics.front().element));
    CHECK(r.diagnostics.front().kind == cursiv::DiagnosticKind::Inserted &&
          !spellings.empty() && spellings.front() == "}");
  }
}

// A token without text, such as the line end a comment carries, validates
// no edit: the `.` is replaced, as it is without the comments.
void a_token_without_text_validates_no_edit(const cursiv::Parser& p) {
  const std::string source = "lines:./*\n*/{d e]/*\n*/";
  const cursiv::ParseResult r = p.parse(source, cursiv::kNoCancel);
  const auto& d = r.diagnostics;
  CHECK(r.accepted && d.size() == 2 &&
        d[0].kind == cursiv::DiagnosticKind::Replaced &&
        d[0].begin == source.find('.') && d[0].end == d[0].begin + 1 &&
        d[1].kind == cursiv::DiagnosticKind::Inserted &&
        d[1].begin == source.find(" e"));
}

// A test of the end of text costs no token: a few bytes repair well within
// the bound.
void an_end_test_costs_no_token(const cursiv::Parser& p) {
  for (const std::string_view text : {"", "x", "postonly:xx"}) {
    const cursiv::ParseResult r = p.parse(text, cursiv::kNoCancel);
    CHECK(std::ranges::none_of(
        r.diagnostics, [](const cursiv::ParseDiagnostic& d) {
          return d.kind == cursiv::DiagnosticKind::Bounded;
        }));
  }
}

// `source` reads within a second, whole unless `faulty`.
void reads_in_time(const cursiv::Parser& p, std::string_view source,
                   bool faulty = false) {
  const auto begin = std::chrono::steady_clock::now();
  const cursiv::ParseResult r = p.parse(source, cursiv::kNoCancel);
  CHECK(std::chrono::steady_clock::now() - begin <
        std::chrono::seconds(support::kSlowdown));
  CHECK(clean(r) != faulty && r.cst().recovered() == faulty);
}

// Blocks nested as deep as a program nests its own cost what they read: sixteen
// levels at twice the readings per level would last minutes.
void a_nested_choice_costs_its_depth(const cursiv::Parser& p) {
  std::string block = "z\n";
  for (unsigned level = 0; level < 16; ++level)
    block = "h:\n{" + block + "}!\n";
  reads_in_time(p, "blocks:" + block);
}

// Nested climbs that all end on one token each ask the callers once: asked
// again from the top, twenty thousand of them would last seconds.
void a_chain_of_bodies_costs_its_depth(const cursiv::Parser& p) {
  std::string source = "bodies:";
  for (unsigned level = 0; level < 20000; ++level) source += "fn ";
  reads_in_time(p, source + "a;");
}

// The stacks of a caret's closure merge over rules that read nothing, and every
// path through a merge reaches the token behind them.
void the_token_behind_rules_that_read_nothing_is_offered(
    const cursiv::Parser& p) {
  for (const char* text : {"few:;", "few:a ;", "few:a a ;"}) {
    const std::string source = text;
    const auto at = static_cast<cursiv::TextOffset>(source.size() - 1);
    CHECK(caret_offers::offered(p, source, at) ==
          (std::vector<std::string>{";", "a"}));
  }
  const std::string many = "empties:a ;";
  const auto parsed = p.parse(many, cursiv::kNoCancel);
  CHECK(parsed.accepted && parsed.diagnostics.empty());
  CHECK(caret_offers::offered(p, many, 10) ==
        (std::vector<std::string>{"!", "(", ";", "a"}));
  reads_in_time(p, "empties: :a ;", true);
}

}  // namespace

void run() {
  const auto parser = tunary::generated::Suite::createParser();
  const cursiv::Parser& p = *parser;
  the_token_behind_rules_that_read_nothing_is_offered(p);
  a_prefix_binds_what_is_tighter(p);
  a_postfix_binds_what_is_tighter(p);
  a_prefix_begins_any_operand(p);
  a_postfix_ends_any_operand(p);
  a_prefix_reads_before_the_primary(p);
  a_prefix_table_leaves_its_left_operand(p);
  what_a_level_refuses(p);
  a_level_builds_its_own_class(p);
  a_cyclic_table_reads_its_levels(p);
  a_newline_ends_what_reads_it(p);
  levels_that_open_a_line_group(p);
  indented_operators_keep_their_level(p);
  a_line_ends_what_its_operators_leave(p);
  an_operator_begins_in_any_of_its_ways(p);
  a_line_ends_what_operators_that_begin_alike_leave(p);
  an_operator_guarded_twice_ends_where_one_fails(p);
  a_node_ends_where_an_operator_does_not_begin(p);
  an_operator_between_blanks_reads_on(p);
  each_place_keeps_the_order_of_its_rules(p);
  a_token_behind_an_implied_one_leaves_the_operator(p);
  a_word_refused_is_not_read_again(p);
  a_comment_a_label_could_begin_ends_a_statement(p);
  a_block_brings_line_ends_back(p);
  blocks_left_open_close_without_a_semicolon(p);
  a_token_without_text_validates_no_edit(p);
  an_end_test_costs_no_token(p);
  a_nested_choice_costs_its_depth(p);
  a_chain_of_bodies_costs_its_depth(p);
  // The fuzz lane writes the binary chains of a table with unary levels, and
  // the parser's tree agrees with the one the table states.
  CHECK(cursiv::fuzzer::lane<Fuzzed>(
            "unary_levels_lr", *parser,
            *tunary::generated::Suite::createAstReflection(), 200,
            0x6b6b6b) == 0);
}

}  // namespace unary_level_cases

int main() {
  infix_operators_cases::run();
  nonassoc_cases::run();
  election_loop_cases::run();
  unary_level_cases::run();
  return cursiv::test::report("InfixOperators_integration_test");
}
