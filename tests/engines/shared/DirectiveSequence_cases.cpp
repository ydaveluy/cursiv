#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "asttreelr/generated/Combined/Module.hpp"
#include "cursiv/Check.hpp"
#include "cursiv/parser/Parser.hpp"
#include "cursiv/syntax-tree/AstReflection.hpp"
#include "cursiv/syntax-tree/CstUtils.hpp"
#include "cursiv/syntax-tree/ParseDiagnostic.hpp"
#include "cursiv/syntax-tree/ParseResult.hpp"
#include "cursiv/workspace/Document.hpp"
#include "engines/shared/Checks.hpp"
#include "engines/shared/DirectiveSequenceGrammar.hpp"

namespace directive_sequence_cases {

// A sequence of several elements that read, under `assign` or `append`, is an
// unnamed data rule: the member takes its parts joined, and one element with
// conditions around it keeps its own value.

namespace {

using namespace tdirseq;

const char* engine = "";

std::string read(const cursiv::Parser& parser, std::string_view text,
                 std::string (*show)(const ast::Doc&)) {
  const std::string source = "dir:" + std::string(text);
  const cursiv::ParseResult r = parser.parse(source, cursiv::kNoCancel);
  const auto* const doc = r.valueAs<ast::Doc>();
  if (!r.accepted || !r.diagnostics.empty() || doc == nullptr)
    return "<refused>";
  return show(*doc);
}

void check(const cursiv::Parser& parser, std::string_view tag,
           std::string_view text, std::string (*show)(const ast::Doc&),
           std::string_view expected) {
  const std::string got =
      read(parser, std::string(tag) + std::string(text), show);
  same_text(engine, text, got, expected);
}

std::string name_of(const ast::Doc& doc) { return std::string(doc.name); }
std::string text_of(const ast::Doc& doc) { return std::string(doc.text); }
std::string op_of(const ast::Doc& doc) {
  return doc.op == Op::equal ? "equal" : "NOTEQUAL";
}
std::string box_of(const ast::Doc& doc) {
  if (doc.box == nullptr) return "<no box>";
  std::string out = "box:";
  for (const auto item : doc.box->items) {
    out += ' ';
    out += item;
  }
  return out;
}
std::string shape_text(const ast::Shape* shape) {
  if (shape == nullptr) return "<none>";
  if (const auto* const wrap = cursiv::ast_cast<ast::Wrap>(shape))
    return "wrap(" + shape_text(wrap->inner) + ")";
  return cursiv::ast_cast<ast::Leaf>(shape) != nullptr ? "leaf" : "<other>";
}
std::string shape_of(const ast::Doc& doc) {
  const auto* const rewrapped = cursiv::ast_cast<ast::Rewrapped>(&doc);
  return rewrapped == nullptr ? "<no shape>" : shape_text(rewrapped->shape);
}
std::string shouts_of(const ast::Doc& doc) {
  const auto* const shouted = cursiv::ast_cast<ast::Shouted>(&doc);
  if (shouted == nullptr) return "<no shouts>";
  std::string out;
  for (const auto& shout : shouted->shouts) {
    if (!out.empty()) out += ' ';
    out += shout.has_value() && shout->has_value() ? std::string(**shout)
                                                   : "<none>";
  }
  return out;
}
void a_nest_writes_the_preceding_operand(const cursiv::Parser& parser) {
  for (std::string_view input : {"dir:nested:x!", "dir:nested:y!"}) {
    cursiv::Document doc{cursiv::TextDocument{}};
    doc.parseResult = parser.parse(input, cursiv::kNoCancel);
    const auto* root = doc.parseResult.valueAs<ast::Indexed>();
    CHECK(doc.parseResult.diagnostics.empty());
    CHECK(root && root->index && root->index->array);
    if (!root || !root->index || !root->index->array) continue;
    const auto sites = cursiv::findNodesForProperty(*root->index, "array",
                                                    cursiv::kNoCancel, &doc);
    CHECK(sites.size() == 1 &&
          sites.front().id == root->index->array->cstNodeId);
  }
  cursiv::Document doc{cursiv::TextDocument{}};
  doc.parseResult = parser.parse("dir:nested:a!y", cursiv::kNoCancel);
  const auto* root = doc.parseResult.valueAs<ast::Indexed>();
  CHECK(root && root->index && root->index->items.size() == 2 &&
        doc.parseResult.diagnostics.empty());
  if (root && root->index) {
    const auto sites = cursiv::findNodesForProperty(*root->index, "items",
                                                    cursiv::kNoCancel, &doc);
    CHECK(sites.size() == 2 && sites[0].text() == "a" &&
          sites[1].text() == "y");
  }
}
std::string names_of(const ast::Doc& doc) {
  std::string out;
  for (const auto name : doc.names) {
    if (!out.empty()) out += ',';
    out += name;
  }
  return out;
}

void a_sequence_stores_its_parts_joined(const cursiv::Parser& p) {
  check(p, "dotted:", "a", name_of, "a");
  check(p, "dotted:", "a.b.c", name_of, "a.b.c");
}

void trivia_is_left_out(const cursiv::Parser& p) {
  check(p, "dotted:", "a . b . c", name_of, "a.b.c");
  check(p, "dotted:", "a\n.\tb", name_of, "a.b");
  check(p, "dotted:", "a . ", name_of, "<refused>");
}

void an_enumeration_takes_the_enumerator_of_that_name(const cursiv::Parser& p) {
  check(p, "enumerated:", "NOT EQUAL", op_of, "NOTEQUAL");
  check(p, "enumerated:", "NOT   EQUAL", op_of, "NOTEQUAL");
  check(p, "enumerated:", "NOT", op_of, "<refused>");
  check(p, "enumerated:", "EQUAL", op_of, "<refused>");
}

void a_text_member_takes_the_joined_spelling(const cursiv::Parser& p) {
  check(p, "spelled:", "NOT EQUAL", text_of, "NOTEQUAL");
  check(p, "spelled:", "NOT\nEQUAL", text_of, "NOTEQUAL");
}

void append_adds_one_joined_element_per_turn(const cursiv::Parser& p) {
  check(p, "listed:", "a:b c:d", names_of, "a:b,c:d");
  check(p, "listed:", "a : b", names_of, "a:b");
  check(p, "listed:", "a:b c", names_of, "<refused>");
}

void a_data_rule_call_is_one_part(const cursiv::Parser& p) {
  check(p, "called:", "a ! b", text_of, "a!B");
  check(p, "called:", "a!b", text_of, "a!B");
}

void conditions_around_one_element_keep_its_value(const cursiv::Parser& p) {
  check(p, "guarded:", "!= (", op_of, "NOTEQUAL");
  check(p, "guarded:", "!= x", op_of, "<refused>");
}

void an_operand_that_builds_a_node_gives_that_node(const cursiv::Parser& p) {
  check(p, "boxed:", "a b c", box_of, "box: a b c");
  check(p, "boxed:", "a", box_of, "box: a");
  check(p, "boxed:", "", box_of, "box:");
}

void a_sequence_holding_one_node_gives_that_node(const cursiv::Parser& p) {
  check(p, "held:", "(a b)", box_of, "box: a b");
  check(p, "held:", "( a )", box_of, "box: a");
  check(p, "held:", "(a b", box_of, "<refused>");
}

void a_region_stays_with_its_sequence(const cursiv::Parser& p) {
  check(p, "tight:", "<<", text_of, "<<");
  check(p, "tight:", "< <", text_of, "<refused>");
  check(p, "skipped:", "<--<", text_of, "<<");
  check(p, "skipped:", "<<", text_of, "<<");
  check(p, "skipped:", "< <", text_of, "<refused>");
}

void a_choice_gives_the_value_of_its_arm(const cursiv::Parser& p) {
  check(p, "chosen:", "=", op_of, "equal");
  check(p, "chosen:", "!=", op_of, "NOTEQUAL");
  check(p, "chosen:", "x", op_of, "<refused>");
}

void a_word_read_in_any_case_names_its_enumerator(const cursiv::Parser& p) {
  check(p, "folded:", "not equal", op_of, "NOTEQUAL");
  check(p, "folded:", "Not EQUAL", op_of, "NOTEQUAL");
  check(p, "anycase:", "equal", op_of, "equal");
  check(p, "anycase:", "EQUAL", op_of, "equal");
  check(p, "anycase:", "mixed:EQUAL", op_of, "equal");
  const auto bounded = p.parse("dir:anycase:mixed:EQUALx", cursiv::kNoCancel);
  CHECK(bounded.accepted && bounded.diagnostics.size() == 1);
  if (bounded.diagnostics.size() == 1)
    CHECK(bounded.diagnostics.front().kind ==
          cursiv::DiagnosticKind::ConversionError);
  check(p, "onecase:", "EQUAL", op_of, "<refused>");
  check(p, "shouts:", "!abcdefghijklmnopqrstuvwxyz !hello", shouts_of,
        "!ABCDEFGHIJKLMNOPQRSTUVWXYZ !HELLO");
  check(p, "shouts:", "abcdefghijklmnopqrstuvwxyz hello", shouts_of,
        "abcdefghijklmnopqrstuvwxyz hello");
  check(p, "rewrapped:", "(x)", shape_of, "leaf");
  check(p, "rewrapped:", "((x)!)", shape_of, "wrap(leaf)");
}

void every_engine(const cursiv::Parser& p) {
  a_sequence_stores_its_parts_joined(p);
  trivia_is_left_out(p);
  an_enumeration_takes_the_enumerator_of_that_name(p);
  a_text_member_takes_the_joined_spelling(p);
  append_adds_one_joined_element_per_turn(p);
  a_data_rule_call_is_one_part(p);
  conditions_around_one_element_keep_its_value(p);
  an_operand_that_builds_a_node_gives_that_node(p);
  a_sequence_holding_one_node_gives_that_node(p);
  a_region_stays_with_its_sequence(p);
  a_choice_gives_the_value_of_its_arm(p);
  a_word_read_in_any_case_names_its_enumerator(p);
  a_nest_writes_the_preceding_operand(p);
}

}  // namespace

void run() {
  engine = "Lr";
  every_engine(*ttree::generated::Combined::createParser());
}

}  // namespace directive_sequence_cases

namespace data_parts_cases {

// A data rule's parts are its token occurrences and its data-rule calls: a
// call is one part, its rule's text.

namespace {

using tdataparts::ast::Name;

struct Parsed {
  bool clean = false;
  std::string parts;
  std::string text;
};

// `misspelt`: the source holds one misspelling, which the parse replaces.
Parsed read(const cursiv::Parser& parser, std::string_view source,
            bool misspelt) {
  const std::string input = "dir:data:" + std::string(source);
  const cursiv::ParseResult r = parser.parse(input, cursiv::kNoCancel);
  const auto* name = r.valueAs<Name>();
  const bool expected =
      misspelt ? r.diagnostics.size() == 1 &&
                     r.diagnostics[0].kind == cursiv::DiagnosticKind::Replaced
               : r.diagnostics.empty();
  Parsed out;
  out.clean = r.accepted && expected && name != nullptr;
  if (out.clean) {
    out.parts = std::string(name->parts);
    out.text = std::string(name->text);
  }
  return out;
}

void check(const cursiv::Parser& parser, std::string_view source,
           std::string_view parts, std::string_view text = {},
           bool misspelt = false) {
  const Parsed got = read(parser, source, misspelt);
  if (!got.clean || got.parts != parts || got.text != text)
    std::printf("  %.*s\n    got      %s | %s\n    expected %.*s | %.*s\n",
                static_cast<int>(source.size()), source.data(),
                got.clean ? got.parts.c_str() : "<refused>", got.text.c_str(),
                static_cast<int>(parts.size()), parts.data(),
                static_cast<int>(text.size()), text.data());
  CHECK(got.clean && got.parts == parts && got.text == text);
}

void a_token_is_a_part(const cursiv::Parser& parser) {
  check(parser, "q a", "a");
  check(parser, "q a . b", "a|.|b");
  check(parser, "q a /* c */ . b", "a|.|b");
}

void a_data_rule_call_is_one_part(const cursiv::Parser& parser) {
  check(parser, "t a", "a");
  check(parser, "t a . b . c", "a|.b|.c");
  check(parser, "d a . b . c", "a|.b|.c");
  check(parser, "j a . b . c", "", "a.b.c");
}

void a_call_is_converted_when_its_converter_yields_text(
    const cursiv::Parser& parser) {
  check(parser, "u a ! b ! c", "a|!B|!C");
}

void a_unit_rule_converts_the_text_of_its_call(const cursiv::Parser& parser) {
  check(parser, "w a b c", "A|B|C");
}

void a_call_that_read_nothing_is_an_empty_part(const cursiv::Parser& parser) {
  check(parser, "o a b", "a||b");
}

void a_token_whose_converter_is_no_text_gives_its_spelling(
    const cursiv::Parser& parser) {
  check(parser, "n 7 , 300", "7|,|300");
}

void a_call_of_one_token_gives_that_token(const cursiv::Parser& parser) {
  check(parser, "p literal;", "literal");
  check(parser, "l a literal b", "a|LITERAL|b");
}

void a_misspelt_token_yields_no_converted_value(const cursiv::Parser& parser) {
  for (const auto source : {"p litera;", "l a litera b", "k litera;"})
    check(parser, source, {}, {}, true);
}

// A text nested deep on either side, each level answering what it read or a
// slice of it, is kept in a few times its length: the larger side grows in
// place, not copied again at each level.
void a_nested_text_is_kept_in_a_few_times_its_length(
    const cursiv::Parser& parser) {
  constexpr unsigned kDepth = 1000;
  // The larger side second, then first; the smaller is kept text, not a view.
  // `r` answers each level whole, `s` less its first byte.
  std::string sources[2], texts[2], sliced;
  texts[1].assign(kDepth, '(');
  for (unsigned i = 0; i < kDepth; ++i) {
    sources[0] += "(( ))";
    texts[0] += "(())";
    sources[1] += "(";
    texts[1] += ")()";
    sliced += "))";
  }
  for (unsigned i = 0; i < kDepth; ++i) sources[1] += ")( )";
  for (int run = 0; run < 4; ++run) {
    const std::string rule = run < 2 ? "r " : "s ";
    const int side = run % 2;
    tdataparts::seen.clear();
    const Parsed got = read(parser, rule + sources[side], false);
    CHECK(got.clean && got.text == (rule == "r " ? texts[side] : sliced));
    // The bytes the texts read at each level span, each counted once.
    std::vector<std::pair<std::uintptr_t, std::uintptr_t>> spans;
    for (const auto text : tdataparts::seen) {
      const auto at = reinterpret_cast<std::uintptr_t>(text.data());
      spans.emplace_back(at, at + text.size());
    }
    std::ranges::sort(spans);
    std::size_t kept = 0;
    std::uintptr_t end = 0;
    for (const auto& [from, to] : spans) {
      if (to > end) kept += to - std::max(from, end);
      end = std::max(end, to);
    }
    if (kept >= 8 * sources[side].size())
      std::printf("  nested %sside %d keeps %zu bytes for a source of %zu\n",
                  rule.c_str(), side, kept, sources[side].size());
    CHECK(kept < 8 * sources[side].size());
  }
}

void every_engine(const cursiv::Parser& parser) {
  a_token_is_a_part(parser);
  a_data_rule_call_is_one_part(parser);
  a_call_is_converted_when_its_converter_yields_text(parser);
  a_unit_rule_converts_the_text_of_its_call(parser);
  a_call_that_read_nothing_is_an_empty_part(parser);
  a_token_whose_converter_is_no_text_gives_its_spelling(parser);
  a_call_of_one_token_gives_that_token(parser);
  a_misspelt_token_yields_no_converted_value(parser);
  a_nested_text_is_kept_in_a_few_times_its_length(parser);
}

}  // namespace

void run() { every_engine(*ttree::generated::Combined::createParser()); }

}  // namespace data_parts_cases

namespace flag_operand_cases {

// A flag's operand reads and writes in the current node: the flag opens no
// node of its own and sets its member on the node current once the operand has
// read -- the wrapper, if the operand nests.

namespace {

using namespace tflagop;

struct Parsers {
  std::unique_ptr<cursiv::Parser> parser;
  std::unique_ptr<cursiv::AstReflection> wrappedReflection;
};

const char* engine = "";

std::string yes(bool b) { return b ? "yes" : "no"; }

std::string show_expr(const ast::Expr* e) {
  if (e == nullptr) return "<null>";
  return std::string(e->text) + (e->parenthesized ? " parenthesized" : "");
}

std::string show_node_expr(const ast::Expr& e) { return show_expr(&e); }

std::string show_decl(const ast::Decl& d) {
  return std::string(d.name) + " hasInit=" + yes(d.hasInit) +
         " init=" + show_expr(d.init) + " always=" + yes(d.isConst) +
         " committed=" + yes(d.isStatic);
}

std::string show_list(const ast::Decl& d) {
  std::string out;
  for (const auto* dim : d.dims) {
    out += ' ';
    out += dim->name;
  }
  return " [" + out + " ]";
}

std::string show_counted(const ast::Decl& d) {
  return std::string(d.name) + " plus=" + yes(d.isStatic) +
         " minus=" + yes(d.isConst) + " list=" + yes(d.isArray) + show_list(d);
}

std::string show_turned(const ast::Decl& d) {
  return std::string(d.name) + " bang=" + yes(d.hasInit) +
         " tight=" + yes(d.isStatic) + " turn=" + yes(d.raw) + show_list(d);
}

std::string show_dims(const ast::Decl& d) {
  return std::string(d.name) + " isArray=" + yes(d.isArray) + show_list(d);
}

std::string show_raw(const ast::Decl& d) {
  return std::string(d.name) + " raw=" + yes(d.raw) +
         " text=" + std::string(d.text);
}

std::string show_pair(const ast::Decl& d) {
  return std::string(d.name) + " static=" + yes(d.isStatic) +
         " const=" + yes(d.isConst) + " hasInit=" + yes(d.hasInit) +
         " init=" + show_expr(d.init) + " hasSize=" + yes(d.hasSize) +
         " size=" + std::string(d.size);
}

std::string show_doubled(const ast::Decl& d) {
  return std::string(d.name) + " isArray=" + yes(d.isArray) +
         " hasInit=" + yes(d.hasInit) + " init=" + show_expr(d.init);
}

std::string show_created(const ast::Decl& d) {
  return std::string(d.name) + " static=" + yes(d.isStatic);
}

template <class T>
std::string read(const cursiv::Parser& parser, std::string_view text,
                 std::string (*show)(const T&)) {
  const std::string source = "dir:" + std::string(text);
  const cursiv::ParseResult r = parser.parse(source, cursiv::kNoCancel);
  const auto* const root = r.valueAs<T>();
  if (!r.accepted || !r.diagnostics.empty() || root == nullptr)
    return "<refused>";
  return show(*root);
}

template <class T>
void check(const cursiv::Parser& parser, std::string_view text,
           std::string (*show)(const T&), std::string_view expected) {
  same_text(engine, text, read<T>(parser, text, show), expected);
}

std::string wrapped_tree(const Parsers& p, std::string_view text) {
  const std::string source = "dir:wrapped:" + std::string(text);
  const cursiv::ParseResult r = p.parser->parse(source, cursiv::kNoCancel);
  if (!r.accepted || !r.diagnostics.empty() || r.value == nullptr)
    return "<refused>";
  const auto name = p.wrappedReflection->getTypeMetaData(r.value->type).name;
  if (name != "Wrap")
    return "decl " + std::string(r.valueAs<ast::Decl>()->name);
  const auto* const wrap = r.valueAs<ast::Wrap>();
  if (wrap->inner == nullptr) return "wrap <no inner>";
  return "wrap bang=" + yes(wrap->bang) + " of decl " +
         std::string(wrap->inner->name);
}

void a_flag_over_a_write_sets_its_member_and_writes_the_node(const Parsers& p) {
  check<ast::Decl>(*p.parser, "init:x = 1", show_decl,
                   "x hasInit=yes init=1 always=yes committed=yes");
  check<ast::Decl>(*p.parser, "init:x ;", show_decl,
                   "x hasInit=no init=<null> always=yes committed=yes");
  check<ast::Decl>(*p.parser, "init:x %1", show_decl,
                   "x hasInit=no init=<null> always=yes committed=yes");
  check<ast::Decl>(*p.parser, "init:x", show_decl,
                   "x hasInit=no init=<null> always=yes committed=yes");
  check<ast::Decl>(*p.parser, "init:x %", show_decl, "<refused>");
  check<ast::Decl>(*p.parser, "init:x =", show_decl, "<refused>");
}

void a_flag_over_a_repetition_that_reads_nothing_still_sets(const Parsers& p) {
  check<ast::Decl>(*p.parser, "counted:x", show_counted,
                   "x plus=yes minus=yes list=yes [ ]");
  check<ast::Decl>(*p.parser, "counted:x ++ --- a b", show_counted,
                   "x plus=yes minus=yes list=yes [ a b ]");
  check<ast::Decl>(*p.parser, "counted:x ----", show_counted, "<refused>");
  check<ast::Decl>(*p.parser, "turned:x", show_turned,
                   "x bang=no tight=no turn=no [ ]");
  check<ast::Decl>(*p.parser, "turned:x !", show_turned,
                   "x bang=yes tight=no turn=no [ ]");
  check<ast::Decl>(*p.parser, "turned:x!", show_turned,
                   "x bang=yes tight=yes turn=no [ ]");
  check<ast::Decl>(*p.parser, "turned:x a", show_turned,
                   "x bang=no tight=no turn=yes [ a ]");
  check<ast::Decl>(*p.parser, "turned:x **! ~a b", show_turned,
                   "x bang=yes tight=yes turn=yes [ a b ]");
}

void a_flag_over_a_list_collects_into_the_node(const Parsers& p) {
  check<ast::Decl>(*p.parser, "dims:x(a, b)", show_dims,
                   "x isArray=yes [ a b ]");
  check<ast::Decl>(*p.parser, "dims:x(a)", show_dims, "x isArray=yes [ a ]");
  check<ast::Decl>(*p.parser, "dims:x()", show_dims, "x isArray=yes [ ]");
  check<ast::Decl>(*p.parser, "dims:x", show_dims, "x isArray=no [ ]");
  check<ast::Decl>(*p.parser, "dims:x(a", show_dims, "<refused>");
}

void a_flag_over_a_value_write_takes_the_value(const Parsers& p) {
  check<ast::Decl>(*p.parser, "raw:x r 'abc'", show_raw,
                   "x raw=yes text='abc'");
  check<ast::Decl>(*p.parser, "raw:x", show_raw, "x raw=no text=");
  check<ast::Decl>(*p.parser, "raw:x r", show_raw, "<refused>");
}

void a_flag_over_a_nest_sets_its_member_on_the_wrapper(const Parsers& p) {
  same_text(engine, "wrapped x!", wrapped_tree(p, "x!"),
            "wrap bang=yes of decl x");
  same_text(engine, "wrapped x", wrapped_tree(p, "x"), "decl x");
}

void flags_in_sequence_each_read_their_own_tokens(const Parsers& p) {
  check<ast::Decl>(*p.parser, "pair:x", show_pair,
                   "x static=no const=no hasInit=no init=<null> hasSize=no "
                   "size=");
  check<ast::Decl>(*p.parser, "pair:$ x = 1", show_pair,
                   "x static=yes const=no hasInit=yes init=1 hasSize=no "
                   "size=");
  check<ast::Decl>(*p.parser, "pair:$ # x [3]", show_pair,
                   "x static=yes const=yes hasInit=no init=<null> hasSize=yes "
                   "size=3");
  check<ast::Decl>(*p.parser, "pair:# x = 2 [4]", show_pair,
                   "x static=no const=yes hasInit=yes init=2 hasSize=yes "
                   "size=4");
  check<ast::Decl>(*p.parser, "pair:# $ x", show_pair, "<refused>");
}

void a_flag_over_a_call_on_an_empty_path_adopts_the_node(const Parsers& p) {
  check<ast::Expr>(*p.parser, "inside:(1)", show_node_expr, "1 parenthesized");
  check<ast::Expr>(*p.parser, "inside:1", show_node_expr, "<refused>");
  check<ast::Expr>(*p.parser, "outside:(1)", show_node_expr, "1 parenthesized");
  check<ast::Expr>(*p.parser, "outside:1", show_node_expr, "<refused>");
}

void a_flag_over_a_recursive_operand_marks_the_node_it_returns(
    const Parsers& p) {
  check<ast::Expr>(*p.parser, "nested:1", show_node_expr, "1");
  check<ast::Expr>(*p.parser, "nested:(1)", show_node_expr, "1 parenthesized");
  check<ast::Expr>(*p.parser, "nested:((1))", show_node_expr,
                   "1 parenthesized");
  check<ast::Expr>(*p.parser, "nested:((1)", show_node_expr, "<refused>");
}

void a_flag_over_a_bare_write_marks_the_node_it_writes(const Parsers& p) {
  check<ast::Decl>(*p.parser, "prefixed:++x", show_raw, "x raw=yes text=++");
  check<ast::Decl>(*p.parser, "prefixed:-- x", show_raw, "x raw=yes text=--");
  check<ast::Decl>(*p.parser, "prefixed:x", show_raw, "x raw=no text=");
  check<ast::Decl>(*p.parser, "prefixed:+x", show_raw, "<refused>");
}

void a_flag_inside_a_flag_sets_its_own_member(const Parsers& p) {
  check<ast::Decl>(*p.parser, "doubled:x(= 1)", show_doubled,
                   "x isArray=yes hasInit=yes init=1");
  check<ast::Decl>(*p.parser, "doubled:x", show_doubled,
                   "x isArray=no hasInit=no init=<null>");
  check<ast::Decl>(*p.parser, "doubled:x(=)", show_doubled, "<refused>");
  for (const bool closed : {false, true}) {
    const std::string source =
        closed ? "dir:doubled:x(= 1)?" : "dir:doubled:x(= 1";
    const auto repaired = p.parser->parse(source, cursiv::kNoCancel);
    const auto* decl = repaired.valueAs<ast::Decl>();
    CHECK(repaired.cst().recovered() && decl && decl->hasInit &&
          decl->isArray == closed);
  }
}

void a_create_inside_a_flag_heads_the_node_the_flag_marks(const Parsers& p) {
  check<ast::Decl>(*p.parser, "created:$ x", show_created, "x static=yes");
  check<ast::Decl>(*p.parser, "created:x", show_created, "x static=no");
}

void every_engine(const Parsers& p) {
  a_flag_over_a_write_sets_its_member_and_writes_the_node(p);
  a_flag_over_a_repetition_that_reads_nothing_still_sets(p);
  a_flag_over_a_list_collects_into_the_node(p);
  a_flag_over_a_value_write_takes_the_value(p);
  a_flag_over_a_nest_sets_its_member_on_the_wrapper(p);
  flags_in_sequence_each_read_their_own_tokens(p);
  a_flag_over_a_call_on_an_empty_path_adopts_the_node(p);
  a_flag_over_a_recursive_operand_marks_the_node_it_returns(p);
  a_flag_over_a_bare_write_marks_the_node_it_writes(p);
  a_flag_inside_a_flag_sets_its_own_member(p);
  a_create_inside_a_flag_heads_the_node_the_flag_marks(p);
}

Parsers lr_parsers() {
  return {ttree::generated::Combined::createParser(),
          ttree::generated::Combined::createAstReflection()};
}

}  // namespace

void run() {
  engine = "Lr";
  every_engine(lr_parsers());
}

}  // namespace flag_operand_cases
