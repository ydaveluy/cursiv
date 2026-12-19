// A suite opens where a line is deeper than the one that opened it and
// closes where a line comes back, one dedent per level, whatever the run is
// made of; the input's end closes what is open.

#include <algorithm>
#include <cstdio>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "cursiv/Check.hpp"
#include "cursiv/CstInvariants.hpp"
#include "cursiv/grammar/Grammar.hpp"
#include "cursiv/grammar/NextFeature.hpp"
#include "cursiv/parser/Parser.hpp"
#include "cursiv/syntax-tree/ParseResult.hpp"
#include "grammars/IndentAst.hpp"
#include "grammars/VirtualStateGrammar.hpp"
#include "indent/generated/G/Module.hpp"
#include "indentcarried/generated/G/Module.hpp"
#include "indentfolded/generated/Cases/Module.hpp"
#include "indentimplied/generated/Cases/Module.hpp"
#include "indentrepaired/generated/G/Module.hpp"

namespace {

// The tree as `name(child child)` words.
void spell(const tindent::ast::Node* n, std::string& out) {
  for (const auto* const k : n->body) {
    if (out.empty() || out.back() != '(') out += ' ';
    out += k->name;
    if (!k->body.empty()) {
      out += '(';
      spell(k, out);
      out += ')';
    }
  }
}

// The tree as words, or empty where the parse complained.
std::string parse_with(const cursiv::Parser& parser, std::string_view text) {
  const cursiv::ParseResult r = parser.parse(text, cursiv::kNoCancel);
  const auto* const doc = r.valueAs<tindent::ast::Node>();
  if (!r.accepted || !r.diagnostics.empty() || doc == nullptr) return "";
  std::string out;
  spell(doc, out);
  if (!out.empty()) out.erase(0, 1);
  return out;
}

// Accepted, with some repair.
bool recovers(const cursiv::Parser& parser, std::string_view text) {
  const cursiv::ParseResult r = parser.parse(text, cursiv::kNoCancel);
  return r.accepted && !r.diagnostics.empty();
}

// Where the first statement's tree ends, or -1 where the parse complained.
long first_end(const cursiv::Parser& parser, std::string_view text) {
  const cursiv::ParseResult r = parser.parse(text, cursiv::kNoCancel);
  const auto* const doc = r.valueAs<tindent::ast::Node>();
  if (!r.accepted || !r.diagnostics.empty() || doc == nullptr ||
      doc->body.empty())
    return -1;
  return static_cast<long>(r.cst()[doc->body[0]->cstNodeId].end);
}

// Whether the caret over [from, to] is offered `word`: a terminal's name or one
// of its spellings.
bool offers_between(const cursiv::Parser& parser, std::string_view text,
                    cursiv::TextOffset from, cursiv::TextOffset to,
                    std::string_view word) {
  const cursiv::ParseResult r = parser.parse(text, cursiv::kNoCancel);
  std::vector<cursiv::NextFeature> next;
  parser.nextFeaturesAt(r.cst(), from, to, next, cursiv::kNoCancel);
  const auto& grammar = parser.getGrammar();
  for (const cursiv::NextFeature& f : next) {
    if (grammar.terminalName(f.feature) == word) return true;
    for (const std::string_view s : grammar.terminalSpellings(f.feature))
      if (s == word) return true;
  }
  return false;
}

bool offers(const cursiv::Parser& parser, std::string_view text,
            cursiv::TextOffset at, std::string_view word) {
  return offers_between(parser, text, at, at, word);
}

// Whether the caret over `|..|` is offered `word`.
bool offers_over(const cursiv::Parser& parser, std::string marked,
                 std::string_view word) {
  const auto from = static_cast<cursiv::TextOffset>(marked.find('|'));
  marked.erase(from, 1);
  const auto to = static_cast<cursiv::TextOffset>(marked.find('|'));
  marked.erase(to, 1);
  return offers_between(parser, marked, from, to, word);
}

std::string parse(std::string_view text) {
  static const auto parser = tindent::generated::G::createParser();
  return parse_with(*parser, text);
}

void an_indent_keeps_an_earlier_repair_reading_alive() {
  namespace g = tindent::folded::generated::Cases;
  const auto engine = g::createParser();
  for (const unsigned count : {40u, 80u}) {
    std::string prefix = "validation x";
    for (unsigned i = 0; i != count; ++i) prefix += " a";
    for (const std::string_view newline : {"\n", "\r\n"}) {
      // The form feed belongs to the run, though no blank of this grammar reads
      // it: the graph reads the indent as the parser does.
      for (const std::string_view indent : {"  ", "\t", "\f  "}) {
        const std::string tail =
            std::string(newline) + std::string(indent) + "z";
        const std::string input = prefix + tail;
        const auto r = engine->parse(input, cursiv::kNoCancel);
        CHECK(r.accepted && r.diagnostics.size() == 1);
        const auto* node = r.valueAs<tvirtual::Node>();
        CHECK(node && node->first && !node->second);
        for (const auto& d : r.diagnostics) {
          CHECK(d.kind == cursiv::DiagnosticKind::Inserted);
          CHECK(d.begin == prefix.size() && d.end == prefix.size());
          const auto spellings =
              engine->getGrammar().terminalSpellings(d.element);
          CHECK(spellings.size() == 1 && spellings.front() == ";");
        }
        unsigned invented = 0;
        r.cst().visitLeaves([&](const cursiv::CstLeaf& leaf) {
          if (leaf.recovered && leaf.begin == leaf.end) ++invented;
        });
        CHECK(invented == 1);

        for (const auto& text : {prefix + ";" + tail, prefix + tail + "!@$"}) {
          const auto valid = engine->parse(text, cursiv::kNoCancel);
          CHECK(valid.accepted && valid.diagnostics.empty());
          const auto* root = valid.valueAs<tvirtual::Node>();
          CHECK(root && root->first == (text == prefix + ";" + tail) &&
                root->second == (text == prefix + tail + "!@$"));
        }
      }
    }
  }
}

// The look-ahead reads on past the indent or the dedent that tells two
// readings of a line apart.
void an_indent_resolves_a_cell() {
  const auto engine = tindent::synthetic::generated::Cases::createParser();
  CHECK(parse_with(*engine, "fork a b\n  c\n    d\n  e\nf\n") ==
        "ab(c(d) e) f");
  for (const bool both : {true, false}) {
    const auto r = engine->parse(
        both ? "closings\n b\n  c\nd" : "closings\n b\n  c\n d\ne",
        cursiv::kNoCancel);
    CHECK(r.accepted && r.diagnostics.empty());
    const auto* node = r.valueAs<tvirtual::Node>();
    CHECK(node && node->first == both && node->second != both);
  }
  // The longer token stands however many levels closed before it.
  CHECK(parse_with(*engine,
                   "apart p:\n q:\n  q:\n   q:\n    q:\n     t\n s=ab\n+\n") ==
        "(p q(q(q(q(t)))) s)");
  std::string block = "picked h\n";
  for (std::string run = " "; run.size() <= 7; run += ' ') {
    block += run + "a\n";
    CHECK(parse_with(*engine, block + "xqab!") == "h x");
  }
}

// At the end of the input a reading's dedent is refused by its guard, and the
// `;` the end implies goes on: both arms read to the end, and the first
// written stays the parse.
void a_refused_dedent_at_the_end_leaves_the_implied_token() {
  const auto engine = tindent::synthetic::generated::Cases::createParser();
  CHECK(parse_with(*engine, "ending x:\n  a\n") == "x(a)");
  CHECK(parse_with(*engine, "ending x:\n  a\n  b") == "x(a b)");
  CHECK(parse_with(*engine, "ending x:\n  a") == "x(a)");
}

// A level a repair dropped closes where a shallower line is read, whoever reads
// it. A first line the indentation refuses drops its level, and every later
// competitor is read without it, so the repair stays the only one.
void tied_readings_share_the_levels_a_line_start_dropped() {
  const auto engine = tindent::synthetic::generated::Cases::createParser();
  for (const std::string_view end : {"% :", "& :"}) {
    std::string text = "  tied h\nA";
    for (unsigned i = 0; i < 100; ++i) text += " +";
    text += " ";
    text += end;
    text += "\n  b\n";
    text += end[0] == '%' ? "!" : "?";
    const auto r = engine->parse(text, cursiv::kNoCancel);
    CHECK(r.accepted && r.diagnostics.size() == 1);
  }
}

void a_dropped_level_closes_in_the_graph() {
  std::string text = "marked z\n    y\n    h:\n";
  for (unsigned i = 0; i != 20; ++i) text += "  z\n";
  text += "+\nz\n";
  const std::size_t fault = text.size();
  text += "    w\n";
  const auto r = tindent::synthetic::generated::Cases::createParser()->parse(
      text, cursiv::kNoCancel);
  CHECK(r.accepted && r.diagnostics.size() == 2);
  if (r.diagnostics.size() == 2) CHECK(r.diagnostics[1].begin >= fault);
}

// A condition on `indent` tests the indent the parse makes: a directive that
// takes no suite leaves the deeper lines after it unread.
void a_condition_tests_the_indent_the_parse_makes() {
  const auto engine = tindent::synthetic::generated::Cases::createParser();
  CHECK(
      engine->parse("bare dir a\nb\n", cursiv::kNoCancel).diagnostics.empty());
  CHECK(!engine->parse("bare dir a\n  b\n", cursiv::kNoCancel)
             .diagnostics.empty());
  CHECK(engine->parse("bare a\n  b\n", cursiv::kNoCancel).diagnostics.empty());
}

}  // namespace

// An insertion that no token comes before stands before the token it is read
// ahead of, past the comments, not at the start of the text.
void an_insertion_with_no_token_before_stands_at_the_next() {
  const auto r = tindent::generated::G::createParser()->parse(
      "# note\n[a]\n", cursiv::kNoCancel);
  CHECK(r.accepted && !r.diagnostics.empty());
  CHECK(r.diagnostics.front().kind == cursiv::DiagnosticKind::Inserted &&
        r.diagnostics.front().begin == 7);
}

int main() {
  const auto carried = tindent::carried::generated::G::createParser();
  for (const auto& [line, next] :
       {std::pair{"\r\n", 'b'}, {"\r", 'c'}, {"\n", 'd'}}) {
    for (const char tail : {'b', 'c', 'd'}) {
      const auto text = std::string("a/*") + line + "*/" + tail;
      const auto r = carried->parse(text, cursiv::kNoCancel);
      CHECK((r.accepted && r.diagnostics.empty()) == (tail == next));
    }
  }
  CHECK(carried->parse("a/*\n\r\n*/b", cursiv::kNoCancel).diagnostics.empty());

  {
    const auto engine = tindent::folded::generated::Cases::createParser();
    CHECK(parse_with(*engine, "quoted\n    \"a\n{b}\"\n    next\nlast") ==
          "b next last");
    CHECK(parse_with(*engine,
                     "quoted\n    \"{a}\n  # {b}\n#\n\"\n    next\nlast") ==
          "a b next last");
    CHECK(parse_with(*engine, "quoted\n    \"a\n{b}}\n    next\nlast") ==
          "b next last");
    const auto bad = engine->parse("quoted\n    \"a\n{b}\"\n  next\nlast",
                                   cursiv::kNoCancel);
    CHECK(!bad.diagnostics.empty());
    // The extra brace is deleted before a newline the bracket mutes.
    const std::string source = "quoted\n    (\"{a{\n}\")\n    next\nlast";
    const auto repaired = engine->parse(source, cursiv::kNoCancel);
    CHECK(repaired.accepted && repaired.diagnostics.size() == 1);
    if (repaired.diagnostics.size() == 1) {
      const auto& d = repaired.diagnostics.front();
      CHECK(d.kind == cursiv::DiagnosticKind::Deleted);
      CHECK(d.begin == source.find("{\n") && d.end == d.begin + 1);
      CHECK(engine->getGrammar().terminalName(d.element) == "NEWLINE");
    }
  }
  a_condition_tests_the_indent_the_parse_makes();
  an_indent_keeps_an_earlier_repair_reading_alive();
  an_insertion_with_no_token_before_stands_at_the_next();
  an_indent_resolves_a_cell();
  a_refused_dedent_at_the_end_leaves_the_implied_token();
  a_dropped_level_closes_in_the_graph();
  tied_readings_share_the_levels_a_line_start_dropped();
  const auto engine = tindent::generated::G::createParser();
  CHECK(parse("a\nb\n") == "a b");
  CHECK(parse("a:\n  b\n  c\nd\n") == "a(b c) d");
  CHECK(parse("a:\n  b:\n    c\n  d\ne\n") == "a(b(c) d) e");
  // Two levels close at once, and the end of input closes what is open.
  CHECK(parse("a:\n  b:\n    c\nd\n") == "a(b(c)) d");
  CHECK(parse("a:\n  b:\n    c\n") == "a(b(c))");
  CHECK(parse("a:\n  b:\n    c") == "a(b(c))");
  // The run is compared as text: tabs, two spaces, eight -- any run deeper
  // than the enclosing one opens, and blank lines in between count for nothing.
  CHECK(parse("a:\n\tb:\n\t\tc\n\n\td\n\ne\n") == "a(b(c) d) e");
  CHECK(parse("a:\n        b\nc:\n  d\n") == "a(b) c(d)");
  // A form feed starts the run again, as in Python: a line of form feeds is
  // blank, the blanks after the last one are the line's run, and one past
  // content is plain trivia.
  CHECK(parse("a:\n  b\n\f\nc\n") == "a(b) c");
  CHECK(parse("a:\n  b:\n    c\n\fd\n") == "a(b(c)) d");
  CHECK(recovers(*engine, "a:\n  b\n \f c\n"));
  // ...and on the last line, where no line ending follows.
  CHECK(parse("a\n\f") == "a");
  CHECK(parse("a:\n  b\n\f") == "a(b)");
  CHECK(parse("a:\n  b\n  \f") == "a(b)");
  CHECK(parse("a:\n  b:\n    c\n\f") == "a(b(c))");
  CHECK(parse("a:\n  b\nc\n\f") == "a(b) c");
  CHECK(parse("a:\n  b\f") == "a(b)");
  CHECK(parse("a:\n  b \f\n") == "a(b)");
  // A line back to no level that was opened is no dedent the grammar takes.
  CHECK(recovers(*engine, "a:\n    b\n  c\n"));
  for (const std::string_view blanks : {"  ", " \t"}) {
    const std::string text = "a:\n    b\n" + std::string(blanks) + "c\n";
    const auto r = engine->parse(text, cursiv::kNoCancel);
    CHECK(std::ranges::any_of(r.diagnostics, [](const auto& d) {
            return d.mixedIndent;
          }) == (blanks == " \t"));
  }
  // A deeper line where no suite opens is an error, and the parse goes on.
  CHECK(recovers(*engine, "a\n  b\nc\n"));
  CHECK(parse("a:\n  b\n") == "a(b)");
  // A line of trivia the newline ends keeps the level wherever it stands, even
  // where an indent may open a body or a dedent close a suite; a deeper line
  // another token reads to its end is content, an indent no suite takes.
  CHECK(parse("lead\n   # c\na\n") == "a");
  CHECK(parse("lead\na\n   # c") == "a");
  CHECK(parse("loose\n  a\n  b\n") == "a b");
  CHECK(parse("loose\n    # c\na\nb\n") == "a b");
  CHECK(parse("loose\na:\n  b\n# c\n  d\n") == "a(b d)");
  CHECK(parse("lead\n   ; c\n; d\na:\n  b\n").empty());
  // EOF also ends a blank line: its run must neither open a suite nor
  // disagree with an existing level, even when tabs and spaces differ.
  for (const std::string_view blank : {"  ", "\t", " \t "}) {
    CHECK(parse("a\n" + std::string(blank)) == "a");
    CHECK(parse("a:\n  b\n" + std::string(blank)) == "a(b)");
    const auto r = engine->parse(blank, cursiv::kNoCancel);
    CHECK(r.accepted && r.diagnostics.empty());
  }
  CHECK(parse("a:\n  b:\n    c\n      ") == "a(b(c))");
  // A dedent the end of input needs stands there, after the trivia of the
  // suite's last line: a line at the suite's level is the suite's.
  {
    CHECK(first_end(*engine, "a:\n  b #x") == 9);
    CHECK(first_end(*engine, "a:\n  b\n  #x") == 11);
    CHECK(first_end(*engine, "a:\n  b:\n    c\n  #x") == 18);
    CHECK(parse_with(*engine, "a:\n  b\n  #x\n") == "a(b)");
    CHECK(parse_with(*engine, "a:\n  b:\n    c\n    #x\n") == "a(b(c))");
    // ...whether or not the end of input stands for a statement's newline.
    const auto synthetic = tindent::synthetic::generated::Cases::createParser();
    CHECK(parse_with(*synthetic, "a:\n  b\n  c") == "a(b c)");
    CHECK(first_end(*synthetic, "a:\n  b #x") == 9);
    CHECK(first_end(*synthetic, "a:\n  b\n  #x") == 11);
    CHECK(first_end(*synthetic, "a:\n  b:\n    c\n  #x") == 18);
  }
  CHECK(parse("a\r\n  ") == "a");
  // Inside brackets a line is a line: no level opens or closes, and a
  // continued line starts no logical line.
  CHECK(parse("a[\n    b\n  c\n]\nd\n") == "a(b c) d");
  CHECK(parse("a:\n  b \\\n\n  d\n") == "a(b d)");
  CHECK(parse("a:\n  b #x\\\nc\n") == "a(b) c");
  // A run neither at a level nor deeper by one -- a tab against spaces --
  // is an error, not a line at the same level.
  CHECK(recovers(*engine, "a:\n\tb\n  c\nd\n"));
  CHECK(parse("a:\n\tb\n  c\nd\n").empty());
  // A level is as wide as its run, whatever the width.
  const std::string wide(70000, ' ');
  CHECK(parse("a:\n" + wide + "b\n" + wide + "c\nd\n") == "a(b c) d");
  CHECK(recovers(*engine, "a:\n" + wide + "b\n  c\nd\n"));
  // The caret replays the indentation's tokens as the tape holds them: a
  // suite's lines are offered past an indent and past a dedent the same.
  CHECK(offers(*engine, "a:\n  b\n  c\n", 5, "ID"));
  CHECK(offers(*engine, "a:\n  b\n  c\n", 9, "ID"));
  CHECK(offers(*engine, "a:\n  b\n  c\n", 11, "ID"));
  CHECK(offers(*engine, "a:\n  b\nc\n", 7, "ID"));
  // Where the text ends the caret's line reads its own run: two levels
  // close before a name, and the first line of a suite opens one.
  CHECK(offers(*engine, "a:\n  b:\n    c\n", 14, "ID"));
  CHECK(offers(*engine, "a:\n  ", 5, "ID"));
  CHECK(!offers(*engine, "a:\n  ", 5, "INDENT"));
  CHECK(!offers(*engine, "a:\n  b\n", 7, "DEDENT"));
  // Inside a bracket a newline is a blank, even where the state before it
  // reads the statement's newline: the list goes on past it.
  {
    for (const auto text :
         {"a[b,\n  c]\n", "a[b\n  ,c]\n", "a:\n  b[c\n  ]\n"}) {
      const std::string source = "joined " + std::string(text);
      const auto r = engine->parse(source, cursiv::kNoCancel);
      CHECK(r.accepted && r.diagnostics.empty());
    }
    CHECK(offers(*engine, "joined a[b,\n  ", 14, "ID"));
    CHECK(offers_over(*engine, "joined a[b\n  ||]\n", "]"));
    CHECK(offers_over(*engine, "joined a[b\n  ||]\n", ","));
    CHECK(offers_over(*engine, "joined a[b[c,\n  d\n  ||", ","));
    // A replay that starts past the items of a suite a rule opened keeps its
    // level: at the items' indentation the next item is offered.
    std::string suite = "single %\n";
    for (int i = 0; i < 40; ++i) suite += "  ab\n";
    suite += "  ";
    CHECK(offers(*engine, suite, static_cast<cursiv::TextOffset>(suite.size()),
                 "ID"));
  }
  // A comment that ends at the caret goes on over what is typed there: no
  // word is offered inside it, and the line's own end still is.
  CHECK(!offers_over(*engine, "a # c||\nb\n", "["));
  CHECK(!offers_over(*engine, "a # c||\nb\n", ":"));
  CHECK(offers(*engine, "a # c\nb\n", 5, "NEWLINE"));
  CHECK(offers_over(*engine, "a ||# c\nb\n", "["));
  // What the end of input adds after the comment, the closers of the open
  // suites, does not hide it.
  CHECK(!offers_over(*engine, "a:\n  b #x||", ":"));
  CHECK(!offers_over(*engine, "a:\n  b #x||", "["));
  const auto bare = tindent::repaired::generated::G::createParser();
  for (const std::string_view separator : {"| ", ""}) {
    const std::string source = "%rules\r\ncolors:\n  | blue\n  " +
                               std::string(separator) +
                               "green\nshapes:\n  | circle\n";
    const auto r = bare->parse(source, cursiv::kNoCancel);
    CHECK(r.accepted && r.diagnostics.empty() == !separator.empty());
    CHECK(cursiv::fuzzer::detail::CstInvariants{}.run(r.cst(), source).ok);
    const auto* doc = r.valueAs<tindent::ast::Node>();
    CHECK(doc && doc->body.size() == 2 && doc->body.back()->name == "shapes");
    const auto at = static_cast<cursiv::TextOffset>(source.find("shapes"));
    const auto leaf = r.cst().leafAfter(at);
    CHECK(leaf < r.cst().size() && r.cst().text(leaf) == "shapes");
  }
  CHECK(parse_with(*bare, "a:\n  b:\n    c\n  d\ne\n") == "a(b(c) d) e");
  CHECK(parse_with(*bare, "a:\n  b\n").empty() == false);
  // Indentation tokens convert what they read, though a dedent reads nothing.
  {
    const auto r = bare->parse("$\n  x\n", cursiv::kNoCancel);
    const auto* const node = r.valueAs<tindent::ast::Counted>();
    CHECK(r.accepted && r.diagnostics.empty() && node != nullptr);
    if (node != nullptr) {
      if (node->name != "[x" || node->dedents != 1)
        std::printf("converted: name \"%.*s\", dedents %lld\n",
                    static_cast<int>(node->name.size()), node->name.data(),
                    static_cast<long long>(node->dedents));
      CHECK(node->name == "[x");
      CHECK(node->dedents == 1);
    }
  }
  // The indentation is read where the newline ends. One that carries the
  // lines of comments leaves a line of content there, whatever column a
  // comment stands at; a comment the newline leaves is a line of content.
  const auto folded = tindent::folded::generated::Cases::createParser();
  CHECK(offers_over(*folded, "a:\n  ||", "ID"));
  CHECK(offers_over(*folded, "a:\r\n\t|b|\r\n", "ID"));
  CHECK(parse_with(*folded, "a:\n  b\n#x\n  c\n") == "a(b c)");
  CHECK(parse_with(*folded, "a:\n  b\n    #x\n  c\n") == "a(b c)");
  CHECK(parse_with(*folded, "a:\n  b\n  #x\nc\n") == "a(b) c");
  CHECK(parse_with(*folded, "a:\n  b\n  #x\n") == "a(b)");
  CHECK(parse_with(*folded, "a:\n  b:\n    c\n    #x\n") == "a(b(c))");
  CHECK(parse_with(*folded, "a:\n#x\n  b\n") == "a(b)");
  CHECK(parse_with(*folded, "a:\n  b\n#x\n#y\n  c\nd\n") == "a(b c) d");
  CHECK(parse_with(*folded, "a:\n  b #x\n  c\n") == "a(b c)");
  CHECK(parse_with(*folded, "crlf (\r\nx)\r\n") == "x");
  CHECK(parse_with(*folded, "crlf (\nx)\n") == "x");
  // The gap before a token runs back over a line end a bracket mutes, and
  // over the comments on either side of it.
  CHECK(parse_with(*folded, "touch (x!)\n") == "x ");
  CHECK(recovers(*folded, "touch (x\n!)\n"));
  CHECK(parse_with(*folded, "touch (x\n?)\n") == "x ");
  CHECK(recovers(*folded, "touch (x ?)\n"));
  for (const char gap : {'\n', ' '}) {
    const std::string text = std::string("touch (x/*a*/") + gap + "/*b*/;)\n";
    const auto r = folded->parse(text, cursiv::kNoCancel);
    CHECK(r.accepted && r.diagnostics.empty() == (gap == '\n'));
    if (gap == '\n') {
      std::string tree;
      if (const auto* doc = r.valueAs<tindent::ast::Node>()) spell(doc, tree);
      CHECK(tree == " x ");
    }
    CHECK(cursiv::fuzzer::detail::CstInvariants{}.run(r.cst(), text).ok);
    std::vector<std::string_view> comments;
    r.cst().visitLeaves([&](const cursiv::CstLeaf& leaf) {
      if (leaf.hidden) comments.push_back(r.cst().text(leaf.id));
    });
    CHECK((comments == std::vector<std::string_view>{"/*a*/", "/*b*/"}));
  }
  CHECK(parse_with(*folded, "touch (x~\n?)\n") == "x ~");
  CHECK(recovers(*folded, "touch (x~\n!)\n"));
  CHECK(parse_with(*folded, "touch (x~/*a*/\n/*b*/;)\n") == "x ~");
  // So does the gap a condition is tested with.
  CHECK(parse_with(*folded, "touch (x\n%%)\n") == "x ");
  CHECK(recovers(*folded, "touch (x %%)\n"));
  {
    const auto r = folded->parse("a:\n  b\n  #x\n      c\n", cursiv::kNoCancel);
    CHECK(r.accepted && !r.diagnostics.empty());
  }
  for (const auto text :
       {"a[[[b]]?\nc\n", "a[[[\n  b\n]]?\nc\n", "a[[?\n  b\n]]]\nc\n"}) {
    const auto r = bare->parse(text, cursiv::kNoCancel);
    CHECK(r.accepted && r.diagnostics.size() == 1);
    if (r.diagnostics.size() == 1)
      CHECK(r.diagnostics[0].kind == cursiv::DiagnosticKind::Replaced);
    const auto* doc = r.valueAs<tindent::ast::Node>();
    CHECK(doc != nullptr);
    std::string tree;
    if (doc) spell(doc, tree);
    CHECK(tree == " a(b) c");
  }
  std::printf("  the suite opens on a deeper line and closes on a shallower\n");
  // The first line of a suite is offered its keywords as the second is.
  {
    const auto kw = tindent::synthetic::generated::Cases::createParser();
    CHECK(offers_over(*kw, "suites top a:\n  |pa|", "pass"));
    CHECK(offers_over(*kw, "suites top a:\n  |pass|\n", "pass"));
    CHECK(offers_over(*kw, "suites top a:\n  pass\n  |pa|", "pass"));
    // A line back at no level closes the suite; one deeper opens a level
    // no statement takes.
    CHECK(offers_over(*kw, "suites top a:\n  pass\n||", "top"));
    CHECK(!offers_over(*kw, "suites top a:\n  pass\n||", "pass"));
    CHECK(!offers_over(*kw, "suites top a:\n  pass\n    ||", "pass"));
    // A dedent the tape added before dropped text closed the suite.
    CHECK(offers_over(*kw, "suites top a:\n  pass\n@@ ||", "top"));
    CHECK(!offers_over(*kw, "suites top a:\n  pass\n@@ ||", "pass"));
  }
  // A bracket its condition refuses opens nothing: the suite after it reads
  // its levels.
  {
    CHECK(parse_with(*engine, "guarded a[b]\nc:\n  d\ne\n") == "a(b) c(d) e");
    for (const std::string_view text :
         {"a [b]\nc:\n  d\ne\n", "a [b\nc:\n  d\ne\n"}) {
      const std::string source = "guarded " + std::string(text);
      const auto r = engine->parse(source, cursiv::kNoCancel);
      CHECK(r.accepted && !r.diagnostics.empty());
      for (const auto& d : r.diagnostics) CHECK(d.begin < 8 + text.find('\n'));
    }
    // A record the tape closes before the token a repair inserts for it is
    // walked, however far past it the caret stands.
    std::string far = "  ] \n    #x:  ]]]block[    aother\t\n  ]b    ";
    for (int i = 0; i < 60; ++i) far += "\nz";
    CHECK(offers(*engine, "guarded " + far,
                 static_cast<cursiv::TextOffset>(far.size() + 8), "NEWLINE"));
  }
  // A rule may open a bracket or a suite that its caller closes: past the
  // rule, the caret still stands inside them.
  {
    for (const std::string_view text :
         {"[a,\n pass]\n", "block b:\n  pass\n  pass\n"}) {
      const std::string source = "joined " + std::string(text);
      const auto r = engine->parse(source, cursiv::kNoCancel);
      CHECK(r.accepted && r.diagnostics.empty());
    }
    CHECK(offers_over(*engine, "joined [a, |pass|]\n", "pass"));
    CHECK(offers_over(*engine, "joined [a,\n |pass|]\n", "pass"));
    CHECK(offers_over(*engine, "joined block b:\n  pass\n  |pass|\n", "pass"));
  }
  return cursiv::test::report("Indent_test");
}
