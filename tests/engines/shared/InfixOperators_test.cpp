#include <algorithm>
#include <chrono>
#include <cstdio>
#include <initializer_list>
#include <iostream>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "cursiv/Check.hpp"
#include "cursiv/FuzzLane.hpp"
#include "cursiv/parser/Parser.hpp"
#include "cursiv/syntax-tree/ParseResult.hpp"
#include "engines/shared/CaretOffers.hpp"
#include "engines/shared/Checks.hpp"
#include "engines/shared/InfixOperatorsGrammar.hpp"
#include "engines/shared/UnaryLevelsGrammar.hpp"
#include "infixoperatorslr/generated/Suite/Module.hpp"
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

void spell(const ast::Expr& expr, std::string& out) {
  if (const auto* const name = cursiv::ast_cast<ast::Name>(&expr)) {
    out += name->name;
    return;
  }
  if (const auto* const listed = cursiv::ast_cast<ast::Listed>(&expr)) {
    for (const ast::Expr* const item : listed->items) {
      out += '[';
      spell(*item, out);
      out += ']';
    }
    return;
  }
  const ast::Expr* left = nullptr;
  const ast::Expr* right = nullptr;
  std::string_view op;
  if (const auto* const text = cursiv::ast_cast<ast::Text>(&expr)) {
    left = text->left;
    right = text->right;
    op = text->op;
  } else {
    const auto& coded = static_cast<const ast::Coded&>(expr);
    left = coded.left;
    right = coded.right;
    op = name_of(coded.op);
  }
  out += '(';
  spell(*left, out);
  out += ' ';
  out += op;
  out += ' ';
  spell(*right, out);
  out += ')';
}

std::string read(const cursiv::Parser& parser, std::string_view text) {
  const std::string source(text);
  const cursiv::ParseResult r = parser.parse(source, cursiv::kNoCancel);
  const auto* const doc = r.valueAs<ast::Doc>();
  if (!r.accepted || !r.diagnostics.empty() || doc == nullptr ||
      doc->value == nullptr)
    return "<refused>";
  std::string out;
  spell(*doc->value, out);
  return out;
}

void check(const cursiv::Parser& parser, std::string_view tag,
           std::string_view text, std::string_view expected) {
  const std::string got = read(parser, std::string(tag) + std::string(text));
  same_text("Lr", text, got, expected);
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
  const cursiv::ParseResult r =
      p.parse("visible:wordy protected a", cursiv::kNoCancel);
  const auto* const decl = r.valueAs<ast::Decl>();
  CHECK(r.accepted && r.diagnostics.size() == 1 && decl != nullptr);
  if (r.diagnostics.size() == 1)
    CHECK(r.diagnostics.front().kind == cursiv::DiagnosticKind::Inserted);
  if (decl != nullptr) CHECK(decl->vis == Vis::Private && decl->name == "a");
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

std::string_view name_of(Mark mark) {
  static constexpr std::string_view kNames[] = {
      "unset", "power", "slash", "divide", "plus", "minus", "le",   "ge",
      "less",  "more",  "MOD",   "REM",    "neg",  "inv",   "bang", "query"};
  return kNames[static_cast<unsigned>(mark)];
}

void spell_marked(const ast::Expr& expr, std::string& out) {
  if (const auto* const name = cursiv::ast_cast<ast::Name>(&expr)) {
    out += name->name;
  } else if (const auto* const pre =
                 cursiv::ast_cast<ast::MarkedPrefix>(&expr)) {
    out += '(';
    out += name_of(pre->op);
    out += ' ';
    spell_marked(*pre->operand, out);
    out += ')';
  } else if (const auto* const post =
                 cursiv::ast_cast<ast::MarkedPostfix>(&expr)) {
    out += '(';
    spell_marked(*post->operand, out);
    out += ' ';
    out += name_of(post->op);
    out += ')';
  } else {
    const auto& marked = static_cast<const ast::Marked&>(expr);
    out += '(';
    spell_marked(*marked.left, out);
    out += ' ';
    out += name_of(marked.op);
    out += ' ';
    spell_marked(*marked.right, out);
    out += ')';
  }
}

// The member written directly, then the expression.
void check_marked(const cursiv::Parser& p, std::string_view text,
                  std::string_view expected) {
  const std::string source = "marking:" + std::string(text);
  const cursiv::ParseResult r = p.parse(source, cursiv::kNoCancel);
  const auto* const doc = r.valueAs<ast::MarkedDoc>();
  std::string got = "<refused>";
  if (r.accepted && r.diagnostics.empty() && doc != nullptr &&
      doc->value != nullptr) {
    got = std::string(name_of(doc->direct)) + ' ';
    spell_marked(*doc->value, got);
  }
  same_text("Lr", text, got, expected);
}

// Each word of a data rule's alternatives gives its constant to the operator
// it spells, as to the member it is assigned to directly.
void an_operator_takes_the_constant_of_its_alternative(
    const cursiv::Parser& p) {
  check_marked(p, "/; a / b", "slash (a slash b)");
  check_marked(p, "÷; a ÷ b", "divide (a divide b)");
  check_marked(p, "/; a ÷ b / c", "slash ((a divide b) slash c)");
  check_marked(p, "÷; a + b - c", "divide ((a plus b) minus c)");
  check_marked(p, "/; a <= b", "slash (a le b)");
  check_marked(p, "/; a > = b", "slash (a ge b)");
  check_marked(p, "/; a IS LESS b", "slash (a less b)");
  check_marked(p, "/; a IS MORE b", "slash (a more b)");
  check_marked(p, "/; a <= b >= c", "<refused>");
  check_marked(p, "/; ~a", "slash (neg a)");
  check_marked(p, "/; ¬a", "slash (inv a)");
  check_marked(p, "/; a!", "slash (a bang)");
  check_marked(p, "/; a?", "slash (a query)");
  check_marked(p, "÷; ~a! ÷ ¬b?",
               "divide ((neg (a bang)) divide (inv (b query)))");
  check_marked(p, "/; a + b / c IS LESS d - e",
               "slash ((a plus (b slash c)) less (d minus e))");
}

// Operators that name their value themselves keep it: a terminal converting
// its whole body, a keyword read as the enumerator it spells and a literal
// given its constant in place.
void an_operator_naming_its_value_keeps_it(const cursiv::Parser& p) {
  check_marked(p, "/; a ^ b ** c", "slash (a power (b power c))");
  check_marked(p, "/; a MOD b % c", "slash ((a MOD b) REM c)");
  check_marked(p, "÷; a MOD b ^ c / d", "divide (a MOD ((b power c) slash d))");
}

void exercise(const cursiv::Parser& p) {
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

}  // namespace

void run() { exercise(*toperators::generated::Suite::createParser()); }

}  // namespace infix_operators_cases

namespace nonassoc_cases {

// A chain of two operators of a `nonassoc` level is an error in the document,
// wherever the chain stands among the other levels.

namespace {

void spell(const tnonassoc::ast::Expr& expr, std::string& out) {
  if (const auto* const atom = cursiv::ast_cast<tnonassoc::ast::Atom>(&expr)) {
    out += atom->name;
    return;
  }
  const auto& binary = static_cast<const tnonassoc::ast::Binary&>(expr);
  out += '(';
  spell(*binary.left, out);
  out += binary.op;
  spell(*binary.right, out);
  out += ')';
}

std::string read(const cursiv::Parser& parser, std::string_view text,
                 std::string_view entry) {
  const std::string source = std::string(entry) + std::string(text);
  const cursiv::ParseResult r = parser.parse(source, cursiv::kNoCancel);
  const auto* const doc = r.valueAs<tnonassoc::ast::Document>();
  if (!r.accepted || !r.diagnostics.empty() || doc == nullptr ||
      doc->value == nullptr)
    return "<refused>";
  std::string out;
  spell(*doc->value, out);
  return out;
}

void check(const cursiv::Parser& parser, std::string_view text,
           std::string_view expected, std::string_view entry = "nonassoc:") {
  const std::string got = read(parser, text, entry);
  same_text("Lr", text, got, expected);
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

void exercise(const cursiv::Parser& parser) {
  one_operator_of_the_level_reads(parser);
  a_chain_of_the_level_is_refused(parser);
  a_chain_behind_a_looser_operator_is_refused(parser);
  parentheses_group_the_chain(parser);
  a_chain_of_a_rule_of_one_level_is_refused(parser);
  an_operator_that_may_begin_with_nothing_groups(parser);
  a_keyword_spelled_as_the_operator_keeps_the_chain_refused(parser);
  a_caret_offers_no_chain(parser);
  a_caret_in_dropped_text_reads_from_before_it(parser);
}

}  // namespace

void run() { exercise(*toperators::generated::Suite::createParser()); }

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

void check_tree(const cursiv::AstReflection& reflection, const cursiv::Cst& cst,
                const cursiv::AstNode& node, const cursiv::AstNode* parent) {
  CHECK(node.parent == parent && node.cstNodeId < cst.size());
  if (node.cstNodeId >= cst.size()) return;
  const auto& span = cst[node.cstNodeId];
  if (parent != nullptr && parent->cstNodeId < cst.size()) {
    const auto& outer = cst[parent->cstNodeId];
    CHECK(outer.begin <= span.begin && span.end <= outer.end);
  }
  reflection.visitProperties(
      node, [&](std::string_view, std::uint32_t, cursiv::AstNode& child) {
        check_tree(reflection, cst, child, &node);
      });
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
    const auto got = shape(result.value);
    if (got != want)
      std::cerr << text << "\nwant: " << want << "\n got: " << got << '\n';
    CHECK(got == want);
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

void spell(const ast::Expr& expr, std::string& out) {
  if (const auto* const name = cursiv::ast_cast<ast::Name>(&expr)) {
    out += name->name;
  } else if (const auto* const block = cursiv::ast_cast<ast::Block>(&expr)) {
    const bool braced = cursiv::ast_cast<ast::Braced>(&expr) != nullptr;
    out += braced ? '{' : '[';
    for (std::size_t i = 0; i < block->items.size(); ++i) {
      if (i != 0) out += braced ? " ; " : " ";
      spell(*block->items[i], out);
    }
    out += braced ? '}' : ']';
  } else if (const auto* const unary = cursiv::ast_cast<ast::Unary>(&expr)) {
    out += '(';
    out += unary->op;
    spell(*unary->operand, out);
    out += ')';
  } else if (const auto* const no = cursiv::ast_cast<ast::Not>(&expr)) {
    out += '(';
    out += no->word;
    out += ' ';
    spell(*no->body, out);
    out += ')';
  } else if (const auto* const post = cursiv::ast_cast<ast::Postfix>(&expr)) {
    out += '(';
    spell(*post->operand, out);
    out += step_name(post->op);
    out += ')';
  } else if (const auto* const wrapped =
                 cursiv::ast_cast<ast::Wrapped>(&expr)) {
    out += '[';
    spell(*wrapped->value, out);
    out += "?]";
  } else {
    const auto& binary = static_cast<const ast::Binary&>(expr);
    out += '(';
    spell(*binary.left, out);
    out += ' ';
    out += binary.op;
    out += ' ';
    spell(*binary.right, out);
    out += ')';
  }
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
  std::string got = "<refused>";
  if (const ast::Expr* const v = value(r); v != nullptr) {
    got.clear();
    spell(*v, got);
  }
  same_text("Lr", text, got, expected);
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
  check(p, "guarded:direct:", "a??", "[[a?]?]");
  check(p, "guarded:direct:", "1", "1");
  check(p, "guarded:compound:", "if?", "[if?]");
  check(p, "guarded:compound:", "else??", "[[else?]?]");
  check(p, "guarded:compound:", "other", "other");
  check(p, "guarded:infix:", "\n1?", "[1?]");
  check(p, "guarded:infix:", "a?+b?", "([a?] + [b?])");
  check(p, "guarded:infix:", "1+b?", "(1 + [b?])");
  check(p, "guarded:gap:", "\na!!", "[[a?]?]");
  check(p, "guarded:word:", "if$", "[if?]");
  check(p, "guarded:word:", "else", "else");
  check(p, "guarded:word:", "else!!", "[[else?]?]");
  check(p, "guarded:scoped:", "a??", "[[a?]?]");
  check(p, "guarded:scoped:", "if", "if");
  check(p, "guarded:overlap:", "!a?", "[a?]");
  CHECK(!p.parse("guarded:compound:other?", cursiv::kNoCancel)
             .diagnostics.empty());
  CHECK(!p.parse("guarded:direct:1?", cursiv::kNoCancel).diagnostics.empty());
  CHECK(!p.parse("guarded:infix:1?", cursiv::kNoCancel).diagnostics.empty());
  CHECK(!p.parse("guarded:gap: a!", cursiv::kNoCancel).diagnostics.empty());
  CHECK(!p.parse("guarded:word:else$", cursiv::kNoCancel).diagnostics.empty());
  CHECK(!p.parse("guarded:word:if$!", cursiv::kNoCancel).diagnostics.empty());
  CHECK(!p.parse("guarded:scoped:if?", cursiv::kNoCancel).diagnostics.empty());
  CHECK(
      !p.parse("guarded:overlap:!!a?", cursiv::kNoCancel).diagnostics.empty());
}

// A newline ends a statement where a reading takes it as a token, and is
// trivia to a reading its operand ended before it.
void a_newline_ends_what_reads_it(const cursiv::Parser& p) {
  const struct {
    std::string_view section, text;
    std::size_t statements;
  } cases[] = {
      {"lines:", "x\n[y]", 2},
      {"lines:", "[]\n[y]\nz", 3},
      {"lines:", "x[y]", 1},
      {"lines:", "x\n.y", 1},
      {"lines:", "x\n?: y", 1},
      {"lines:", "when\nb -> a\nelse -> a\nend", 1},
      {"lines:", "when\nelse -> a = b\nend\nx", 2},
      // A blank in front of the newline changes nothing.
      {"lines:", "x \n[y]", 2},
      {"lines:", "x \n.y", 1},
      {"lines:", "when\nb -> a\nelse -> a \nend", 1},
      {"lines:", "when\nb \n-> a\nend", 1},
      {"heads:", "h\n", 1},
      {"heads:", "h []-\n", 1},
      {"heads:", "h\n[]-\n", 2},
      {"heads:", "h \n[]-\n", 2},
      // A bracket that opens operators of one level or two mutes line ends.
      {"indexed:", "x[a]\ny[b!]", 2},
      {"indexed:", "x[a\n]\ny[b!\n]", 2},
      {"indexed:", "once x[a\n]", 1},
  };
  for (const auto& sample : cases) {
    // The AST holds views into the text it was read from: keep it alive.
    const std::string source =
        std::string(sample.section) + std::string(sample.text);
    const cursiv::ParseResult r = p.parse(source, cursiv::kNoCancel);
    const auto* const lines = r.valueAs<ast::Lines>();
    const std::size_t read = lines != nullptr ? lines->items.size() : 0;
    const bool ok = r.accepted && r.diagnostics.empty() &&
                    !r.cst().recovered() && read == sample.statements;
    if (!ok)
      std::printf("  %.*s: %zu diagnostics, %zu statements\n",
                  static_cast<int>(sample.text.size()), sample.text.data(),
                  r.diagnostics.size(), read);
    CHECK(ok);
  }
}

// Operators of two levels that may open a line group as their levels tell.
void levels_that_open_a_line_group(const cursiv::Parser& p) {
  const struct {
    std::string_view text, expected;
  } cases[] = {
      {"a\n&& b\n|| d\n|| e", "(((a && b) || d) || e)"},
      {"a\n|| b\n&& d\n|| e", "((a || (b && d)) || e)"},
      {"a || b && d", "(a || (b && d))"},
      {"a\n\n|| b\n\n&& d", "(a || (b && d))"},
      {"a && b\nd || e", "(a && b) ; (d || e)"},
      {"a\nb", "a ; b"},
      // A comment's line end is a line end: to the operators too.
      {"a /* c\n */ && b", "(a && b)"},
      {"a /* c\n */ b", "a ; b"},
  };
  for (const auto& sample : cases) {
    const std::string source = "logic:" + std::string(sample.text);
    const cursiv::ParseResult r = p.parse(source, cursiv::kNoCancel);
    const auto* const lines = r.valueAs<ast::Lines>();
    std::string got = "<refused>";
    if (r.accepted && r.diagnostics.empty() && lines != nullptr) {
      got.clear();
      for (const ast::Expr* const item : lines->items) {
        if (!got.empty()) got += " ; ";
        spell(*item, got);
      }
    }
    same_text("Lr", sample.text, got, sample.expected);
  }
}

void virtual_operator_prefixes_keep_their_levels(const cursiv::Parser& p) {
  const struct {
    std::string_view text, expected;
  } cases[] = {
      {"one:x\n  a\n", "(x++)"},
      {"one:x\n  b\n", "(x--)"},
      {"postonly:x\n  a\n", "(x++)"},
      {"postonly:x\n  b\n", "(x--)"},
      {"postonly:x\na\n", "<refused>"},
      {"postin:x\n  a\n", "(x++)"},
      {"postin:x\n  b\n", "(x--)"},
      {"postin:x\n*y\n  a\n", "(x * (y++))"},
      {"postin:x\n*y\n  b\n", "((x * y)--)"},
      {"postin:x\n*y\n*z\n  b\n", "(((x * y) * z)--)"},
      {"postout:\n  x\na\n", "(x++)"},
      {"postout:\n  x\nb\n", "(x--)"},
      {"postout:\n  x\n  *y\na\n", "(x * (y++))"},
      {"postout:\n  x\n  *y\nb\n", "((x * y)--)"},
      {"prein:\n  a x*y\n", "((+x) * y)"},
      {"prein:\n  b x*y\n", "(-(x * y))"},
      {"preout:\n  start\na x*y\n", "((+x) * y)"},
      {"preout:\n  start\nb x*y\n", "(-(x * y))"},
      {"binaryin:x\n  a\ny\n  a\nz\n", "((x + y) + z)"},
      {"binaryin:x\n  b\ny\n  b\nz\n", "(x - (y - z))"},
      {"binaryin:x\n  b\ny\n  a\nz\n", "(x - (y + z))"},
      {"binaryin:x\n  a\ny\n  b\nz\n", "((x + y) - z)"},
      {"binaryin:x\n  c\ny\n", "(x < y)"},
      {"binaryin:x\n  c\ny\n  c\nz\n", "<refused>"},
      {"binaryout:\n  x\na\n  y\na\n  z\n", "((x + y) + z)"},
      {"binaryout:\n  x\nb\n  y\nb\n  z\n", "(x - (y - z))"},
      {"binaryout:\n  x\nb\n  y\na\n  z\n", "(x - (y + z))"},
      {"binaryout:\n  x\na\n  y\nb\n  z\n", "((x + y) - z)"},
      {"binaryout:\n  x\nc\n  y\n", "(x < y)"},
      {"binaryout:\n  x\nc\n  y\nc\n  z\n", "<refused>"},
      {"postin:x\na\n", "<refused>"},
      {"postout:\n  x\n  a\n", "<refused>"},
      {"mixed:x\n*y\n  a\n", "(x * (y++))"},
      {"mixed:x\n*y\n  b\n", "((x * y)--)"},
      {"mixed:x\n*y\n++", "(x * (y++))"},
      {"mixed:x\n*y\n--", "((x * y)--)"},
      {"bothin:x\n  a\ny\n  a\nz\n", "((x + y) + z)"},
      {"bothin:x\n  b\ny\n  b\nz\n", "(x - (y - z))"},
      {"bothin:x\n  b\ny\n  a\nz\n", "(x - (y + z))"},
      {"bothin:x\n  a\ny\n  b\nz\n", "((x + y) - z)"},
      {"bothin:x\n  c\ny\n  c\nz\n", "<refused>"},
      {"bothout:\n  x\na\n  y\na\n  z\n", "((x + y) + z)"},
      {"bothout:\n  x\nb\n  y\nb\n  z\n", "(x - (y - z))"},
      {"bothout:\n  x\nb\n  y\na\n  z\n", "(x - (y + z))"},
      {"bothout:\n  x\na\n  y\nb\n  z\n", "((x + y) - z)"},
      {"bothout:\n  x\nc\n  y\nc\n  z\n", "<refused>"},
      {"one:;x r\n  a\n", "(x++)"},
      {"one:r\n  a\n", "(r++)"},
      {"postonly:;x r\n  b\n", "(x--)"},
      {"postin:;x r\n*y\n  b\n", "((x * y)--)"},
      {"postout:\n  ;x r\n  *y\nb\n", "((x * y)--)"},
      {"prein:\n  b ;x r*y\n", "(-(x * y))"},
      {"prein:\n  b r*y\n", "(-(r * y))"},
      {"preout:\n  start\nb ;x r*y\n", "(-(x * y))"},
      {"binaryin:;x r\n  b\ny\n  a\n;z r\n", "(x - (y + z))"},
      {"binaryout:\n  ;x r\nb\n  y\na\n  ;z r\n", "(x - (y + z))"},
      {"one:x r\n  a\n", "<refused>"},
  };
  for (const auto tag : {"indented:direct:", "indented:named:"})
    for (const auto& sample : cases)
      check(p, tag, sample.text, sample.expected);
}

// A line that opens with an operator a looser level's node would give its
// operand to begins a statement.
void a_line_ends_what_its_operators_leave(const cursiv::Parser& p) {
  const struct {
    std::string_view text, expected;
  } cases[] = {
      {"a < b\n-c", "(a < b) ; (-c)"},
      {"a < b - c", "(a < (b - c))"},
      {"a < b\n-c * d", "(a < b) ; ((-c) * d)"},
      {"a * b\n-c", "(a * b) ; (-c)"},
      {"a < b -\nc", "(a < (b - c))"},
      {"a < b\n* c", "<refused>"},
  };
  // The guard written in the operator's rule, or in a rule that one calls,
  // alone or as one of two alternatives.
  for (const char* const section :
       {"gapped:", "factored:", "either:", "eitherrule:"})
    for (const auto& sample : cases) {
      const std::string source =
          std::string(section) + std::string(sample.text);
      const cursiv::ParseResult r = p.parse(source, cursiv::kNoCancel);
      const auto* const lines = r.valueAs<ast::Lines>();
      std::string got = "<refused>";
      if (r.accepted && r.diagnostics.empty() && !r.cst().recovered() &&
          lines != nullptr) {
        got.clear();
        for (const ast::Expr* const item : lines->items) {
          if (!got.empty()) got += " ; ";
          spell(*item, got);
        }
      }
      same_text(section, sample.text, got, sample.expected);
    }
  // Where the second alternative holds, a blank before the line end, the
  // operator reads on.
  for (const char* const section : {"either:", "eitherrule:"}) {
    const std::string source = std::string(section) + "a < b \n-c";
    const cursiv::ParseResult r = p.parse(source, cursiv::kNoCancel);
    std::string got;
    if (const auto* const lines = r.valueAs<ast::Lines>();
        lines != nullptr && r.diagnostics.empty())
      for (const ast::Expr* const item : lines->items) spell(*item, got);
    same_text(section, "a < b \n-c", got, "(a < (b - c))");
  }
}

// An operator two gap tests guard leaves its left operand to the looser
// node wherever one of them fails.
void an_operator_guarded_twice_ends_where_one_fails(const cursiv::Parser& p) {
  const struct {
    std::string_view text, expected;
  } cases[] = {
      {"a * b -c", "(a * (b - c))"},
      {"a * b \n -c", "(a * b) ; (-c)"},
      {"a * b\n-c", "(a * b) ; (-c)"},
      {"a * b-c", "<refused>"},
  };
  for (const auto& sample : cases) {
    const std::string source = "spaced:" + std::string(sample.text);
    const cursiv::ParseResult r = p.parse(source, cursiv::kNoCancel);
    const auto* const lines = r.valueAs<ast::Lines>();
    std::string got = "<refused>";
    if (r.accepted && r.diagnostics.empty() && !r.cst().recovered() &&
        lines != nullptr) {
      got.clear();
      for (const ast::Expr* const item : lines->items) {
        if (!got.empty()) got += " ; ";
        spell(*item, got);
      }
    }
    same_text("Lr", sample.text, got, sample.expected);
  }
}

// Inside `[`, line ends are blanks, to the line's terminal and to a test of
// the gap alike; inside a `{` they count again, until its `}`.
void a_block_brings_line_ends_back(const cursiv::Parser& p) {
  const struct {
    std::string_view section, text, expected;
  } cases[] = {
      {"lines:", "[a {b\nc} d]", "[a {b ; c} d]"},
      {"lines:", "[{b\n[c\nd]\n}]", "[{b ; [c d]}]"},
      {"lines:", "[{a\n} b\nc]", "[{a} b c]"},
      {"lines:", "{a\nb}\nc", "{a ; b} ; c"},
      {"lines:", "[a {b c} d]", "<refused>"},
      // A line end inside a comment the grammar names ends a line too.
      {"lines:", "a /* c\n */ b", "a ; b"},
      {"lines:", "{a /* c\n */ b}", "{a ; b}"},
      {"lines:", "[a /* c\n */ b]", "[a b]"},
      {"lines:", "a /* c\n */\nb", "a ; b"},
      {"lines:", "a /* c */ .b", "(a . b)"},
      {"lines:", "a /* c\n */ .b", "(a . b)"},
      {"glued:", "a\nbc", "a ; c"},
      {"glued:", "a/*\n*/b", "<refused>"},
      {"glued:", "a\n.b", "a ; b"},
      {"glued:", "a /*\n*/ .b", "<refused>"},
      // Where both arms read the text, the first is taken.
      {"told:", "x c", "{} ; x ; c"},
      {"told:", "x\nc", "[] ; x ; c"},
      {"told:", "x /*\n*/ c", "[] ; x ; c"},
      {"gapped:", "[a\n- b]", "[(a - b)]"},
      {"gapped:", "[a\n< b]\n-c", "[(a < b)] ; (-c)"},
      {"gapped:", "{a\n-b\n}", "{a ; (-b)}"},
      {"gapped:", "[{a\n-b\n}\n- c]", "[({a ; (-b)} - c)]"},
      {"gapped:", "{[a\n-b]\n-c\n}", "{[(a - b)] ; (-c)}"},
  };
  for (const auto& sample : cases) {
    const std::string source =
        std::string(sample.section) + std::string(sample.text);
    const cursiv::ParseResult r = p.parse(source, cursiv::kNoCancel);
    const auto* const lines = r.valueAs<ast::Lines>();
    std::string got = "<refused>";
    if (r.accepted && r.diagnostics.empty() && !r.cst().recovered() &&
        lines != nullptr) {
      got.clear();
      for (const ast::Expr* const item : lines->items) {
        if (!got.empty()) got += " ; ";
        spell(*item, got);
      }
    }
    same_text("Lr", sample.text, got, sample.expected);
  }
}

// Blocks the text leaves open are closed by their `}` alone: a statement ends
// before a `}` without a `;`.
void blocks_left_open_close_without_a_semicolon(const cursiv::Parser& p) {
  const cursiv::ParseResult r = p.parse("gapped:{a\n{b", cursiv::kNoCancel);
  const auto* const lines = r.valueAs<ast::Lines>();
  std::string got;
  if (lines != nullptr)
    for (const ast::Expr* const item : lines->items) spell(*item, got);
  CHECK(r.accepted && got == "{a ; {b}}" && r.diagnostics.size() == 1);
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

// Blocks nested as deep as a program nests its own cost what they read: sixteen
// levels at twice the readings per level would last minutes.
void a_nested_choice_costs_its_depth(const cursiv::Parser& p) {
  std::string block = "z\n";
  for (unsigned level = 0; level < 16; ++level)
    block = "h:\n{" + block + "}!\n";
  const std::string source = "blocks:" + block;
  const auto begin = std::chrono::steady_clock::now();
  const cursiv::ParseResult r = p.parse(source, cursiv::kNoCancel);
  CHECK(std::chrono::steady_clock::now() - begin < std::chrono::seconds(1));
  CHECK(r.accepted && r.diagnostics.empty() && !r.cst().recovered());
}

// Nested climbs that all end on one token each ask the callers once: asked
// again from the top, twenty thousand of them would last seconds.
void a_chain_of_bodies_costs_its_depth(const cursiv::Parser& p) {
  std::string source = "bodies:";
  for (unsigned level = 0; level < 20000; ++level) source += "fn ";
  source += "a;";
  const auto begin = std::chrono::steady_clock::now();
  const cursiv::ParseResult r = p.parse(source, cursiv::kNoCancel);
  CHECK(std::chrono::steady_clock::now() - begin < std::chrono::seconds(1));
  CHECK(r.accepted && r.diagnostics.empty() && !r.cst().recovered());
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
}

void exercise(const cursiv::Parser& p) {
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
  virtual_operator_prefixes_keep_their_levels(p);
  a_line_ends_what_its_operators_leave(p);
  an_operator_guarded_twice_ends_where_one_fails(p);
  a_block_brings_line_ends_back(p);
  blocks_left_open_close_without_a_semicolon(p);
  a_token_without_text_validates_no_edit(p);
  an_end_test_costs_no_token(p);
  a_nested_choice_costs_its_depth(p);
  a_chain_of_bodies_costs_its_depth(p);
}

}  // namespace

void run() {
  const auto parser = tunary::generated::Suite::createParser();
  exercise(*parser);
  const std::string text = "empties:a ;";
  const auto parsed = parser->parse(text, cursiv::kNoCancel);
  CHECK(parsed.accepted && parsed.diagnostics.empty());
  CHECK(parsed.cst().size() >= (1u << 16));
  CHECK(caret_offers::offered(*parser, text, 10) ==
        (std::vector<std::string>{"!", "(", ";", "a"}));
  // The fuzz lane writes the binary chains of a table with unary levels, and
  // the parser's tree agrees with the one the table states.
  cursiv::fuzzer::lane<Fuzzed>("unary_levels_lr", *parser,
                               *tunary::generated::Suite::createAstReflection(),
                               200, 0x6b6b6b);
}

}  // namespace unary_level_cases

int main() {
  cursiv::test::countExpectations();
  infix_operators_cases::run();
  nonassoc_cases::run();
  election_loop_cases::run();
  unary_level_cases::run();
  return cursiv::test::report("InfixOperators_test");
}
