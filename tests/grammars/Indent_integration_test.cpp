// A suite opens where a line is deeper than the one that opened it and
// closes where a line comes back, one dedent per level, whatever the run is
// made of; the input's end closes what is open.

#include <algorithm>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "cursiv/Check.hpp"
#include "cursiv/ParseHelper.hpp"
#include "cursiv/grammar/Grammar.hpp"
#include "cursiv/parser/Parser.hpp"
#include "cursiv/syntax-tree/Cst.hpp"
#include "cursiv/syntax-tree/ParseResult.hpp"
#include "grammars/IndentAst.hpp"
#include "indent/generated/G/Module.hpp"
#include "indentcarried/generated/G/Module.hpp"
#include "indentfolded/generated/Cases/Module.hpp"
#include "indentimplied/generated/Cases/Module.hpp"
#include "indentrepaired/generated/G/Module.hpp"
#include "support/CaretOffers.hpp"
#include "support/Checks.hpp"

using caret_offers::check_offers;
using cursiv::Parser;

namespace {

// The tree as `name(child child)` words.
void spell(const tindent::ast::Node& n, std::string& out) {
  for (const auto* const k : n.body) {
    if (!out.empty() && out.back() != '(') out += ' ';
    out += k->name;
    if (!k->body.empty()) {
      out += '(';
      spell(*k, out);
      out += ')';
    }
  }
}

std::string tree_of(const cursiv::ParseResult& r) {
  std::string out;
  if (const auto* const doc = r.valueAs<tindent::ast::Node>()) spell(*doc, out);
  return out;
}

void check(const Parser& parser, std::string_view text, std::string_view tree) {
  same_text(text, tree_of(read_clean(parser, text)), tree);
}

// Checks which of its two readings a text gets.
void check_reading(const Parser& parser, std::string_view text, bool first) {
  const auto r = read_clean(parser, text);
  const auto* const node = r.valueAs<tindent::ast::Readings>();
  CHECK(node && node->first == first && node->second != first);
}

// Reads a text that must be accepted with a repair. The result borrows the
// text.
cursiv::ParseResult read_repaired(const Parser& parser, std::string_view text) {
  auto r = parser.parse(text, cursiv::kNoCancel);
  const bool repaired = r.accepted && !r.diagnostics.empty();
  if (!repaired) show_text("not repaired", text);
  CHECK(repaired);
  return r;
}

void check_first_ends_the_text(const Parser& parser, std::string_view text) {
  const auto r = read_clean(parser, text);
  const auto* const doc = r.valueAs<tindent::ast::Node>();
  CHECK(doc && !doc->body.empty() &&
        r.cst()[doc->body[0]->cstNodeId].end == text.size());
}

void a_line_break_a_comment_holds_is_told_by_what_follows(
    const Parser& carried) {
  for (const auto& [line, next] :
       {std::pair{"\r\n", 'b'}, {"\r", 'c'}, {"\n", 'd'}})
    for (const char tail : {'b', 'c', 'd'}) {
      const auto text = std::string("a/*") + line + "*/" + tail;
      if (tail == next)
        read_clean(carried, text);
      else
        rejects(carried, text);
    }
  read_clean(carried, "a/*\n\r\n*/b");
  read_clean(carried, "+x\ndx\rcx");
  read_clean(carried, "+x/*\n*/dx/*\r*/cx");
  // A condition reads it as the rule does.
  read_clean(carried, "?\nd");
  read_clean(carried, "?/*\n*/d");
  rejects(carried, "?/*\n*/c");
}

void a_line_comes_back_to_a_level(const Parser& plain) {
  check(plain, "a\nb\n", "a b");
  check(plain, "a:\n  b\n", "a(b)");
  check(plain, "a:\n  b\n  c\nd\n", "a(b c) d");
  check(plain, "a:\n  b:\n    c\n  d\ne\n", "a(b(c) d) e");
  // Two levels close at once, and the end of input closes what is open.
  check(plain, "a:\n  b:\n    c\nd\n", "a(b(c)) d");
  check(plain, "a:\n  b:\n    c\n", "a(b(c))");
  check(plain, "a:\n  b:\n    c", "a(b(c))");
  check(plain, "nested a:\n  b\n  c", "a(b c)");
  check(plain, "nested a:\n  b:\n    c", "a(b(c))");
  check(plain, "nested a:\n  b:\n    c\n  d\n", "a(b(c) d)");
  // A condition reads the closing of a block, which is no end of the text.
  check(plain, "tested a:\n  b\n  *\n", "a(b() *)");
  check(plain, "tested a:\n  b:\n    c\n  *\n", "a(b(c) *)");
  check(plain, "tested a:\n  b:\n    c\n*\n", "a(b(c)) *");
  check(plain, "tested a:\n  b:\n    c\n", "a(b(c()))");
  for (const auto* const text :
       {"led a:\n  b\n", "led a:\n  b\n\n", "led a:\n  b:\n    c\n"})
    read_clean(plain, text);
  // A line back to no level that was opened is no dedent the grammar takes,
  // and a deeper line where no suite opens is an error too.
  read_repaired(plain, "a:\n    b\n  c\n");
  read_repaired(plain, "a\n  b\nc\n");
  CHECK(read_repaired(plain, "  a").diagnostics.size() == 1);
}

// The run is compared as text: any run deeper than the enclosing one opens,
// and blank lines in between count for nothing.
void a_run_is_compared_as_text(const Parser& plain) {
  check(plain, "a:\n\tb:\n\t\tc\n\n\td\n\ne\n", "a(b(c) d) e");
  check(plain, "a:\n        b\nc:\n  d\n", "a(b) c(d)");
  // A tab against spaces is an error, not a line at the same level.
  read_repaired(plain, "a:\n\tb\n  c\nd\n");
  for (const std::string blanks : {"  ", " \t"}) {
    const auto text = "a:\n    b\n" + blanks + "c\n";
    const auto r = read_repaired(plain, text);
    CHECK(std::ranges::any_of(r.diagnostics, [](const auto& d) {
            return d.mixedIndent;
          }) == (blanks == " \t"));
  }
  // A level is as wide as its run, whatever the width.
  const std::string wide(70000, ' ');
  check(plain, "a:\n" + wide + "b\n" + wide + "c\nd\n", "a(b c) d");
  read_repaired(plain, "a:\n" + wide + "b\n  c\nd\n");
}

// A form feed starts the run again, as in Python: a line of form feeds is
// blank, the blanks after the last one are the line's run, and one past
// content is plain trivia.
void a_form_feed_starts_the_run_again(const Parser& plain) {
  check(plain, "a:\n  b\n\f\nc\n", "a(b) c");
  check(plain, "a:\n  b:\n    c\n\fd\n", "a(b(c)) d");
  read_repaired(plain, "a:\n  b\n \f c\n");
  // ...and on the last line, where no line ending follows.
  check(plain, "a\n\f", "a");
  check(plain, "a:\n  b\n\f", "a(b)");
  check(plain, "a:\n  b\n  \f", "a(b)");
  check(plain, "a:\n  b:\n    c\n\f", "a(b(c))");
  check(plain, "a:\n  b\nc\n\f", "a(b) c");
  check(plain, "a:\n  b\f", "a(b)");
  check(plain, "a:\n  b \f\n", "a(b)");
}

// A line of trivia the newline ends keeps the level wherever it stands, even
// where an indent may open a body or a dedent close a suite; a deeper line
// another token reads to its end is content, an indent no suite takes.
void a_line_of_trivia_keeps_the_level(const Parser& plain) {
  check(plain, "lead\n   # c\na\n", "a");
  check(plain, "lead\na\n   # c", "a");
  check(plain, "loose\n  a\n  b\n", "a b");
  check(plain, "loose\n    # c\na\nb\n", "a b");
  check(plain, "loose\na:\n  b\n# c\n  d\n", "a(b d)");
  rejects(plain, "lead\n   ; c\n; d\na:\n  b\n");
}

// The run of a blank line the input ends neither opens a suite nor disagrees
// with a level, even when tabs and spaces differ.
void the_end_of_input_ends_a_blank_line(const Parser& plain) {
  for (const std::string blank : {"  ", "\t", " \t "}) {
    check(plain, "a\n" + blank, "a");
    check(plain, "a:\n  b\n" + blank, "a(b)");
    check(plain, blank, "");
  }
  check(plain, "a:\n  b:\n    c\n      ", "a(b(c))");
  check(plain, "a\r\n  ", "a");
}

// A dedent the end of input needs stands there, after the trivia of the
// suite's last line: a line at the suite's level is the suite's. So it is
// whether or not the end of input stands for a statement's newline.
void a_dedent_at_the_end_stands_after_the_trivia(const Parser& plain,
                                                 const Parser& synthetic) {
  for (const Parser* const parser : {&plain, &synthetic})
    for (const auto* const text :
         {"a:\n  b #x", "a:\n  b\n  #x", "a:\n  b:\n    c\n  #x"})
      check_first_ends_the_text(*parser, text);
  check(plain, "a:\n  b\n  #x\n", "a(b)");
  check(plain, "a:\n  b:\n    c\n    #x\n", "a(b(c))");
  check(synthetic, "a:\n  b\n  c", "a(b c)");
}

// Inside brackets a line is a line: no level opens or closes, and a continued
// line starts no logical line.
void a_bracket_mutes_the_indentation(const Parser& plain) {
  check(plain, "a[\n    b\n  c\n]\nd\n", "a(b c) d");
  check(plain, "a:\n  b \\\n\n  d\n", "a(b d)");
  check(plain, "a:\n  b #x\\\nc\n", "a(b) c");
  // A newline is a blank there, even where the state before it reads the
  // statement's newline: the list goes on past it.
  for (const auto* const text : {"joined a[b,\n  c]\n", "joined a[b\n  ,c]\n",
                                 "joined a:\n  b[c\n  ]\n"})
    read_clean(plain, text);
  check_offers(plain, "joined a[b,\n  <|>", {"ID"});
  check_offers(plain, "joined a[b\n  <|>]\n", {",", "[", "]"});
  check_offers(plain, "joined a[b[c,\n  d\n  <|>", {",", "[", "]"});
}

// A bracket its condition refuses opens nothing: the suite after it reads its
// levels.
void a_refused_bracket_opens_nothing(const Parser& plain) {
  check(plain, "guarded a[b]\nc:\n  d\ne\n", "a(b) c(d) e");
  for (const std::string_view text :
       {"guarded a [b]\nc:\n  d\ne\n", "guarded a [b\nc:\n  d\ne\n"}) {
    const auto r = read_repaired(plain, text);
    for (const auto& d : r.diagnostics) CHECK(d.begin < text.find('\n'));
  }
}

// A rule may open a bracket or a suite that its caller closes: past the rule,
// the caret still stands inside them.
void a_rule_opens_what_its_caller_closes(const Parser& plain) {
  read_clean(plain, "joined [a,\n pass]\n");
  read_clean(plain, "joined block b:\n  pass\n  pass\n");
  check_offers(plain, "joined [a, <|pass|>]\n", {"NEWLINE", "pass"});
  check_offers(plain, "joined [a,\n <|pass|>]\n", {"NEWLINE", "pass"});
  check_offers(plain, "joined block b:\n  pass\n  <|pass|>\n",
               {"[", "block", "pass"});
}

// The caret replays the indentation's tokens as the tape holds them: a
// suite's lines are offered past an indent and past a dedent the same.
void a_caret_replays_the_levels(const Parser& plain) {
  check_offers(plain, "a:\n  <|>b\n  c\n", {"ID"});
  check_offers(plain, "a:\n  b\n  <|>c\n", {"ID"});
  check_offers(plain, "a:\n  b\n  c\n<|>", {"ID"});
  check_offers(plain, "a:\n  b\n<|>c\n", {"ID"});
  // Where the text ends the caret's line reads its own run: two levels close
  // before a name, and the first line of a suite opens one.
  check_offers(plain, "a:\n  b:\n    c\n<|>", {"ID"});
  check_offers(plain, "a:\n  <|>", {"ID"});
  check_offers(plain, "a:\n  b\n<|>", {"ID"});
  // A blank line amid the text is typed as the last one is.
  check_offers(plain, "a:\n  b\n  <|>\n  c\n", {"ID"});
  check_offers(plain, "a\n<|>\nb\n", {"ID"});
  check_offers(plain, "a:\n  b\n\n  <|>\n\nc\n", {"ID"});
  // A replay that starts past the items of a suite a rule opened keeps its
  // level: at the items' indentation the next item is offered.
  std::string suite = "single %\n";
  for (int i = 0; i < 40; ++i) suite += "  ab\n";
  check_offers(plain, suite + "  <|>", {"ID"});
  // A record the tape closes before the token a repair inserts for it is
  // walked, however far past it the caret stands.
  std::string far = "guarded   ] \n    #x:  ]]]block[    aother\t\n  ]b    ";
  for (int i = 0; i < 60; ++i) far += "\nz";
  check_offers(plain, far + "<|>", {":", "NEWLINE", "["});
}

// A comment that ends at the caret goes on over what is typed there: no word
// is offered inside it, and the line's own end still is.
void a_comment_goes_on_at_the_caret(const Parser& plain) {
  check_offers(plain, "a # c<|>\nb\n", {"NEWLINE"});
  check_offers(plain, "a <|># c\nb\n", {":", "NEWLINE", "["});
  // What the end of input adds after the comment, the closers of the open
  // suites, does not hide it.
  check_offers(plain, "a:\n  b #x<|>", {"NEWLINE"});
}

// The first line of a suite is offered its keywords as the second is.
void a_suite_is_offered_its_keywords(const Parser& synthetic) {
  check_offers(synthetic, "suites top a:\n  <|pa|>", {"pass"});
  check_offers(synthetic, "suites top a:\n  <|pass|>\n", {"pass"});
  check_offers(synthetic, "suites top a:\n  pass\n  <|pa|>", {"pass"});
  // A line back at no level closes the suite; one deeper opens a level no
  // statement takes.
  check_offers(synthetic, "suites top a:\n  pass\n<|>", {"top"});
  check_offers(synthetic, "suites top a:\n  pass\n    <|>", {});
  // A dedent the tape added before dropped text closed the suite.
  check_offers(synthetic, "suites top a:\n  pass\n@@ <|>", {"top"});
}

// An insertion that no token comes before stands before the token it is read
// ahead of, past the comments, not at the start of the text.
void an_insertion_with_no_token_before_stands_at_the_next(const Parser& plain) {
  const auto r = read_repaired(plain, "# note\n[a]\n");
  CHECK(!r.diagnostics.empty() &&
        r.diagnostics.front().kind == cursiv::DiagnosticKind::Inserted &&
        r.diagnostics.front().begin == 7);
}

// A longer token stands however short the other is and whatever levels one
// reading alone closed before it.
void a_level_one_reading_closes_hides_no_token(const Parser& plain) {
  check_reading(plain, "lines\nxc\n  d\nab", false);
}

// The look-ahead reads on past the indent or the dedent that tells two
// readings of a line apart.
void an_indent_resolves_a_cell(const Parser& synthetic) {
  check(synthetic, "fork a b\n  c\n    d\n  e\nf\n", "ab(c(d) e) f");
  check_reading(synthetic, "closings\n b\n  c\nd", true);
  check_reading(synthetic, "closings\n b\n  c\n d\ne", false);
  // The longer token stands however many levels closed before it.
  check(synthetic, "apart p:\n q:\n  q:\n   q:\n    q:\n     t\n s=ab\n+\n",
        "(p q(q(q(q(t)))) s)");
  std::string block = "picked h\n";
  for (std::string run = " "; run.size() <= 7; run += ' ') {
    block += run + "a\n";
    check(synthetic, block + "xqab!", "h x");
  }
}

// At the end of the input a reading's dedent is refused by its guard, and the
// `;` the end implies goes on: both arms read to the end, and the first
// written stays the parse.
void a_refused_dedent_at_the_end_leaves_the_implied_token(
    const Parser& synthetic) {
  check(synthetic, "ending x:\n  a\n", "x(a)");
  check(synthetic, "ending x:\n  a\n  b", "x(a b)");
  check(synthetic, "ending x:\n  a", "x(a)");
}

// The end that closes a block still is the end to a condition.
void a_condition_tells_the_end_from_a_dedent(const Parser& synthetic) {
  check(synthetic, "shut a:\n  b", "a(b )");
  check(synthetic, "shut a:\n  b:\n    c\n", "a(b(c ) )");
  check(synthetic, "shut a:\n  b\nc\n", "a(b ()) c");
  check(synthetic, "shut a*\n  b\nc\n", "a(b) c");
  read_repaired(synthetic, "shut a*\n  b");
}

// A token is implied where no other arm takes the dedent, not where the one
// that takes it fails later.
void a_dedent_an_arm_takes_implies_no_token(const Parser& synthetic) {
  read_clean(synthetic, "gapped x:\n  a\n!");
  rejects(synthetic, "gapped x:\n  a\n?");
}

// A level a repair dropped closes where a shallower line is read, whoever reads
// it. A first line the indentation refuses drops its level, and every later
// competitor is read without it, so the repair stays the only one.
void tied_readings_share_the_levels_a_line_start_dropped(
    const Parser& synthetic) {
  std::string head = "  tied h\nA";
  for (unsigned i = 0; i < 100; ++i) head += " +";
  for (const std::string tail : {" % :\n  b\n!", " & :\n  b\n?"}) {
    const auto text = head + tail;
    CHECK(read_repaired(synthetic, text).diagnostics.size() == 1);
  }
}

void a_dropped_level_closes_in_the_graph(const Parser& synthetic) {
  std::string text = "marked z\n    y\n    h:\n";
  for (unsigned i = 0; i != 20; ++i) text += "  z\n";
  text += "+\nz\n";
  const std::size_t fault = text.size();
  text += "    w\n";
  const auto r = read_repaired(synthetic, text);
  CHECK(r.diagnostics.size() == 2 && r.diagnostics[1].begin >= fault);
}

// A condition on `indent` tests the indent the parse makes: a directive that
// takes no suite leaves the deeper lines after it unread.
void a_condition_tests_the_indent_the_parse_makes(const Parser& synthetic) {
  read_clean(synthetic, "bare dir a\nb\n");
  read_clean(synthetic, "bare a\n  b\n");
  rejects(synthetic, "bare dir a\n  b\n");
}

// A typo in a three-byte delimiter is replaced, and the statement after it
// sees its own newline and level.
void a_replaced_bracket_keeps_the_levels(const Parser& repaired) {
  check(repaired, "a:\n  b:\n    c\n  d\ne\n", "a(b(c) d) e");
  check(repaired, "a:\n  b\n", "a(b)");
  for (const auto* const text :
       {"a[[[b]]?\nc\n", "a[[[\n  b\n]]?\nc\n", "a[[?\n  b\n]]]\nc\n"}) {
    const auto r = read_repaired(repaired, text);
    CHECK(r.diagnostics.size() == 1 &&
          r.diagnostics[0].kind == cursiv::DiagnosticKind::Replaced);
    same_text(text, tree_of(r), "a(b) c");
  }
}

void a_repaired_suite_leaves_the_next_definition(const Parser& repaired) {
  for (const std::string separator : {"| ", ""}) {
    const auto text = "%rules\r\ncolors:\n  | blue\n  " + separator +
                      "green\nshapes:\n  | circle\n";
    const auto r = cursiv::test::expectValidTree(repaired, text);
    CHECK(r.accepted && r.diagnostics.empty() == !separator.empty());
    const auto* const doc = r.valueAs<tindent::ast::Node>();
    CHECK(doc && doc->body.size() == 2 && doc->body.back()->name == "shapes");
    const auto leaf =
        r.cst().leafAfter(static_cast<cursiv::TextOffset>(text.find("shapes")));
    CHECK(leaf < r.cst().size() && r.cst().text(leaf) == "shapes");
  }
}

// A repair goes back before the first word of a suite: the indent is not read
// with what stands before it.
void a_first_line_takes_the_mark_it_lacks(const Parser& repaired) {
  const auto text = "%rules\ncolors:\n  blue\n  | green\nshapes:\n  | circle\n";
  const auto r = read_repaired(repaired, text);
  CHECK(r.diagnostics.size() == 1 &&
        r.diagnostics[0].kind == cursiv::DiagnosticKind::Inserted &&
        r.diagnostics[0].begin == 17);
  same_text(text, tree_of(r), "colors(blue green) shapes(circle)");
}

// The kept parse stands where the text is read again from.
void a_caret_is_told_after_a_repaired_suite(const Parser& repaired) {
  check_offers(repaired, ":\n  b:\n   a:\n  b\n \f<|>", {"ID"});
}

// The dedents read where a repair ends begin no reading before it.
void a_caret_behind_a_suite_left_empty_is_answered(const Parser& synthetic,
                                                   const Parser& repaired) {
  check_offers(synthetic, "part x:\n p:\n  q:\n s=ab\npart<|> y:\n  p\n",
               {":", "=", "NEWLINE"});
  check_offers(repaired, "a:\n  b:\n   a:\n  b\n \f<|>", {"ID"});
}

// Indentation tokens convert what they read, though a dedent reads nothing.
void an_indentation_token_converts_what_it_reads(const Parser& repaired) {
  const auto r = read_clean(repaired, "$\n  x\n");
  const auto* const node = r.valueAs<tindent::ast::Counted>();
  CHECK(node && node->name == "[x" && node->dedents == 1);
}

// The indentation is read where the newline ends. One that carries the lines
// of comments leaves a line of content there, whatever column a comment stands
// at; a comment the newline leaves is a line of content.
void a_newline_carries_the_lines_of_comments(const Parser& folded) {
  check_offers(folded, "a:\n  <|>", {"ID"});
  check_offers(folded, "a:\r\n\t<|b|>\r\n", {"ID"});
  check(folded, "a:\n  b\n#x\n  c\n", "a(b c)");
  check(folded, "a:\n  b\n    #x\n  c\n", "a(b c)");
  check(folded, "a:\n  b\n  #x\nc\n", "a(b) c");
  check(folded, "a:\n  b\n  #x\n", "a(b)");
  check(folded, "a:\n  b:\n    c\n    #x\n", "a(b(c))");
  check(folded, "a:\n#x\n  b\n", "a(b)");
  check(folded, "a:\n  b\n#x\n#y\n  c\nd\n", "a(b c) d");
  check(folded, "a:\n  b #x\n  c\n", "a(b c)");
  read_repaired(folded, "a:\n  b\n  #x\n      c\n");
}

// The gap before a token runs back over a line end a bracket mutes, and over
// the comments on either side of it.
void a_gap_holds_the_line_ends_a_bracket_mutes(const Parser& folded) {
  check(folded, "crlf (\r\nx)\r\n", "x");
  check(folded, "crlf (\nx)\n", "x");
  check(folded, "touch (x!)\n", "x ");
  check(folded, "touch (x\n?)\n", "x ");
  check(folded, "touch (x~\n?)\n", "x ~");
  check(folded, "touch (x~/*a*/\n/*b*/;)\n", "x ~");
  // So does the gap a condition is tested with, or begins with.
  check(folded, "touch (x\n%%)\n", "x ");
  check(folded, "parted (x )\n", "x");
  check(folded, "parted (x\n)\n", "x");
  for (const auto* const text :
       {"touch (x\n!)\n", "touch (x ?)\n", "touch (x~\n!)\n", "touch (x %%)\n",
        "parted (x)\n"})
    read_repaired(folded, text);
  for (const std::string gap : {"\n", " "}) {
    const auto text = "touch (x/*a*/" + gap + "/*b*/;)\n";
    const auto r = cursiv::test::expectValidTree(folded, text);
    CHECK(r.accepted && r.diagnostics.empty() == (gap == "\n"));
    if (gap == "\n") same_text(text, tree_of(r), "x ");
    std::vector<std::string_view> comments;
    for (const auto leaf : hidden_leaves(r))
      comments.push_back(r.cst().text(leaf));
    CHECK((comments == std::vector<std::string_view>{"/*a*/", "/*b*/"}));
  }
}

// A token whose reading turns on the gap before it is read again past the line
// ends a bracket mutes, and the comments there are kept once.
void a_token_behind_a_muted_line_end_is_read_again(const Parser& folded) {
  check(folded, "doubled (x>>)\n", "x >>");
  check(folded, "listed (a\nb)\n", "a b");
  check_offers(folded, "listed (a\nb<|>", {")"});
  for (const std::string gap : {" ", "\n", " \n # a\n "}) {
    check(folded, "labeled (x" + gap + "a:" + gap + "b)\n", "x a b");
    check_offers(folded, "listed (a" + gap + "<|>", {")", "NAME"});
  }
  for (const std::string gap : {" ", "\n", " /*a*/\n ", "\n/*a*/\n"}) {
    const auto text = "doubled (x" + gap + ">>)\n";
    const auto r = cursiv::test::expectValidTree(folded, text);
    CHECK(r.accepted && r.diagnostics.empty());
    same_text(text, tree_of(r), "x >");
    CHECK(hidden_leaves(r).size() == (gap.size() > 1 ? 1u : 0u));
  }
}

// The line end a bracket mutes is a blank for a region that hides no comment.
void a_muted_line_end_leaves_its_region_its_trivia(const Parser& folded) {
  for (const std::string gap : {" ", "\n", "\n  ", " \r\n\n "}) {
    check(folded, "bared (x," + gap + "y, z)\n", "x y z");
    rejects(folded, "bared (x, # a" + gap + "\ny, z)\n");
    rejects(folded, "bared (x," + gap + "# a\ny, z)\n");
  }
}

// What a message expects and what the caret is offered are read past it.
void a_muted_line_end_is_never_expected(const Parser& folded) {
  for (const std::string gap : {" ", "\n", "\n\n  "}) {
    const auto r = read_repaired(folded, "bared (x, $" + gap + "y, z)\n");
    CHECK(r.diagnostics.size() == 1 &&
          r.diagnostics[0].kind == cursiv::DiagnosticKind::Deleted &&
          folded.getGrammar().terminalName(r.diagnostics[0].element) == "ID");
    check_offers(folded, "listed (a" + gap + "# b<|>\nc)\n", {});
    check_offers(folded, "listed (a # b" + gap + "\n<|>\nc)\n", {")", "NAME"});
  }
}

// Two readings of an opening quote live until the closing delimiter.
void an_indent_keeps_two_readings_of_a_quote(const Parser& folded) {
  check(folded, "quoted\n    \"a\n{b}\"\n    next\nlast", "b next last");
  check(folded, "quoted\n    \"{a}\n  # {b}\n#\n\"\n    next\nlast",
        "a b next last");
  check(folded, "quoted\n    \"a\n{b}}\n    next\nlast", "b next last");
  rejects(folded, "quoted\n    \"a\n{b}\"\n  next\nlast");
  // A quote reads no line end, even in a bracket that mutes them: it goes with
  // the extra brace.
  rejects(folded, "quoted\n    (\"{a\n}\")\n    next\nlast");
  const std::string text = "quoted\n    (\"{a{\n}\")\n    next\nlast";
  const auto r = read_repaired(folded, text);
  CHECK(r.diagnostics.size() == 1);
  for (const auto& d : r.diagnostics) {
    CHECK(d.kind == cursiv::DiagnosticKind::Deleted);
    CHECK(d.begin == text.find("{\n") && d.end == d.begin + 2);
  }
}

void an_indent_keeps_an_earlier_repair_reading_alive(const Parser& folded) {
  for (const unsigned count : {40u, 80u}) {
    std::string prefix = "validation x";
    for (unsigned i = 0; i != count; ++i) prefix += " a";
    for (const std::string newline : {"\n", "\r\n"}) {
      // The form feed belongs to the run, though no blank of this grammar reads
      // it: the graph reads the indent as the parser does.
      for (const std::string indent : {"  ", "\t", "\f  "}) {
        const auto tail = newline + indent + "z";
        check_reading(folded, prefix + ";" + tail, true);
        check_reading(folded, prefix + tail + "!@$", false);

        const auto text = prefix + tail;
        const auto r = read_repaired(folded, text);
        const auto* const node = r.valueAs<tindent::ast::Readings>();
        CHECK(node && node->first && !node->second);
        CHECK(r.diagnostics.size() == 1);
        for (const auto& d : r.diagnostics) {
          CHECK(d.kind == cursiv::DiagnosticKind::Inserted);
          CHECK(d.begin == prefix.size() && d.end == prefix.size());
          const auto spellings =
              folded.getGrammar().terminalSpellings(d.element);
          CHECK(spellings.size() == 1 && spellings.front() == ";");
        }
        unsigned invented = 0;
        r.cst().visitLeaves([&](const cursiv::CstLeaf& leaf) {
          if (leaf.recovered && leaf.begin == leaf.end) ++invented;
        });
        CHECK(invented == 1);
      }
    }
  }
}

void a_string_left_open_in_a_suite_is_offered_nothing(const Parser& synthetic) {
  check_offers(synthetic, "texts a:\n  b \"c\"\n  <|>", {"ID"});
  check_offers(synthetic, "texts a:\n  b \"c<|>", {});
}

}  // namespace

int main() {
  cursiv::test::countExpectations();
  a_line_break_a_comment_holds_is_told_by_what_follows(
      *tindent::carried::generated::G::createParser());

  const auto plain = tindent::generated::G::createParser();
  const auto synthetic = tindent::synthetic::generated::Cases::createParser();
  a_line_comes_back_to_a_level(*plain);
  a_run_is_compared_as_text(*plain);
  a_form_feed_starts_the_run_again(*plain);
  a_line_of_trivia_keeps_the_level(*plain);
  the_end_of_input_ends_a_blank_line(*plain);
  a_dedent_at_the_end_stands_after_the_trivia(*plain, *synthetic);
  a_bracket_mutes_the_indentation(*plain);
  a_refused_bracket_opens_nothing(*plain);
  a_rule_opens_what_its_caller_closes(*plain);
  a_caret_replays_the_levels(*plain);
  a_comment_goes_on_at_the_caret(*plain);
  an_insertion_with_no_token_before_stands_at_the_next(*plain);
  a_level_one_reading_closes_hides_no_token(*plain);

  a_suite_is_offered_its_keywords(*synthetic);
  an_indent_resolves_a_cell(*synthetic);
  a_refused_dedent_at_the_end_leaves_the_implied_token(*synthetic);
  a_condition_tells_the_end_from_a_dedent(*synthetic);
  a_dedent_an_arm_takes_implies_no_token(*synthetic);
  tied_readings_share_the_levels_a_line_start_dropped(*synthetic);
  a_dropped_level_closes_in_the_graph(*synthetic);
  a_condition_tests_the_indent_the_parse_makes(*synthetic);
  a_string_left_open_in_a_suite_is_offered_nothing(*synthetic);

  const auto repaired = tindent::repaired::generated::G::createParser();
  a_replaced_bracket_keeps_the_levels(*repaired);
  a_repaired_suite_leaves_the_next_definition(*repaired);
  a_first_line_takes_the_mark_it_lacks(*repaired);
  a_caret_is_told_after_a_repaired_suite(*repaired);
  an_indentation_token_converts_what_it_reads(*repaired);
  a_caret_behind_a_suite_left_empty_is_answered(*synthetic, *repaired);

  const auto folded = tindent::folded::generated::Cases::createParser();
  a_newline_carries_the_lines_of_comments(*folded);
  a_gap_holds_the_line_ends_a_bracket_mutes(*folded);
  a_token_behind_a_muted_line_end_is_read_again(*folded);
  a_muted_line_end_leaves_its_region_its_trivia(*folded);
  a_muted_line_end_is_never_expected(*folded);
  an_indent_keeps_two_readings_of_a_quote(*folded);
  an_indent_keeps_an_earlier_repair_reading_alive(*folded);
  return cursiv::test::report("Indent_integration_test");
}
