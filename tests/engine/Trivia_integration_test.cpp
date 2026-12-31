#include <algorithm>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "cursiv/Check.hpp"
#include "cursiv/ParseHelper.hpp"
#include "cursiv/parser/Parser.hpp"
#include "cursiv/syntax-tree/ParseResult.hpp"
#include "engine/TriviaGrammar.hpp"
#include "support/CaretOffers.hpp"
#include "support/Checks.hpp"
#include "trivialr/generated/Lr/Module.hpp"

using caret_offers::check_offers;

namespace trivia_cases {

// Trivia: two ignored terminals reading one text are no tie, a blank keeps the
// refusal at its head, and a newline between two delimiters is a blank.

namespace {

void two_ignored_terminals_may_read_one_text(const cursiv::Parser& parser) {
  for (const std::string_view text : {"tied:a  b \t c", "ranked:a  b \t c"}) {
    const auto r = read_clean(parser, text);
    const auto* const root = r.valueAs<ttrivia::ast::Node>();
    CHECK(root != nullptr && root->body.size() == 3);
  }
}

// A blank that refuses two tabs at its head reads them inside it, and two
// that would open it are refused, however the lexer crosses blanks.
void a_blank_keeps_its_head_refusal(const cursiv::Parser& parser) {
  const auto inside = read_clean(parser, "refusing:a \t\t b\tc");
  const auto* const root = inside.valueAs<ttrivia::ast::Node>();
  CHECK(root != nullptr && root->body.size() == 3);
  for (const std::string_view text : {"refusing:a\t\tb", "refusing:\t\ta"})
    rejects(parser, text);
}

// A state reads for itself the text of an operator that another state read,
// where that operator may start as a note does.
void a_sign_is_read_where_a_longer_operator_stands(
    const cursiv::Parser& parser) {
  for (const std::string_view text :
       {"assigned:a:=.b", "assigned:a:=$b-c", "assigned:a--x\n:=.b"}) {
    const auto r = read_clean(parser, text);
    const auto* const root = r.valueAs<ttrivia::ast::Node>();
    CHECK(root != nullptr && root->body.size() == 1 &&
          root->body.front()->body.size() == 2);
  }
  const auto r = read_clean(parser, "assigned:a @b");
  const auto* const root = r.valueAs<ttrivia::ast::Node>();
  CHECK(root != nullptr && root->body.size() == 2);
}

// A comment left open is kept as the trivia it would be, in a grammar whose
// other regions read its bytes as a token. One the lexer refused in its middle
// is skipped too, and the note spans every byte the fault takes: the comments
// skipped in a row and the bytes dropped beside them.
void an_open_comment_is_skipped_where_it_is_trivia(
    const cursiv::Parser& parser) {
  const struct {
    std::string_view text;
    cursiv::TextOffset begin, end;
  } cases[] = {
      {"ranked:a /*open", 9, 15},
      {"ranked:a /* x * y */ b", 9, 20},
      {"ranked:a /* x * y */ /* z * w */ b", 9, 32},
      {"ranked:a /* x * y */ @ b", 9, 22},
      {"ranked:a @ /* x * y */ b", 9, 22},
      {"ranked:a /* x * y */ @ /* z * w */ b", 9, 34},
  };
  for (const auto& sample : cases) {
    const cursiv::ParseResult r = parser.parse(sample.text, cursiv::kNoCancel);
    const bool spans =
        r.diagnostics.size() == 1 &&
        r.diagnostics.front().kind == cursiv::DiagnosticKind::Replaced &&
        r.diagnostics.front().begin == sample.begin &&
        r.diagnostics.front().end == sample.end;
    if (!spans) show_text("not one skipped comment", sample.text);
    CHECK(spans);
  }
}

// The trivia in front of a region's first token is its caller's, which skips
// none here; the region's own blanks stand between its tokens and before its
// `eof`.
void a_region_head_is_its_callers(const cursiv::Parser& parser) {
  for (const std::string_view text :
       {"tied: a", "tied: ", "ranked: a", "refusing: a"})
    rejects(parser, text);
  for (const std::string_view text : {"tied:a", "tied:a b ", "tied:"})
    read_clean(parser, text);
}

// An implied token's condition reads the trivia of the place it stands in, so
// a comment a region skips stands in no way there.
void an_implied_condition_reads_the_trivia_of_its_place(
    const cursiv::Parser& parser) {
  for (const std::string_view text :
       {"twice:k x y t k x y e", "twice:k x y t k x /*c*/ y e"})
    read_clean(parser, text);
}

// An implied token takes the trivia that a tight token, or a region of blanks,
// refuses beside it, however the pair is written; a token they take blocks it.
// A rule that a tight and a spaced token both follow reads each of them.
void a_tight_shift_leaves_a_spaced_token_implied(const cursiv::Parser& parser) {
  const auto check = [&](std::string_view source, std::string_view name) {
    const auto r = read_clean(parser, source);
    const auto* pair = r.valueAs<ttrivia::ast::Node>();
    if (pair != nullptr && pair->body.size() == 1) pair = pair->body.front();
    same_text(source, pair != nullptr ? pair->name : "<none>", name);
  };
  for (const std::string text : {"xy", "x y", "x;y", "x ; y"}) {
    const bool together = text == "xy";
    for (const std::string& source :
         {"tightfirst:" + text, "spacedfirst:" + text, "ahead:a " + text + " !",
          "ahead:a " + text + " ?"})
      check(source, together ? "x" : "y");
    check("rules:" + text, together ? "xy" : "y");
  }
  const std::pair<std::string_view, std::string_view> cases[] = {
      {"shared:qxy", "y"},     {"shared:qx z", "z"},   {"shared:qxz", "z"},
      {"shared:qx;y!", "!"},   {"lineend:xy", "x"},    {"lineend:x y", "x"},
      {"lineend:x\ny", "y"},   {"lineend:x\n;y", "y"}, {"twins:xy", "x"},
      {"twins:xy ?", "?"},     {"twins:x y", "y"},     {"twins:x;y", "y"},
      {"implieds:xy", "x"},    {"implieds:x y", "y"},  {"implieds:x y !", "!"},
      {"implieds:x,y !", "!"},
  };
  for (const auto& [source, name] : cases) check(source, name);
}

void empty_rules_keep_hidden_trivia_once(const cursiv::Parser& parser) {
  const auto gap = std::string_view("nullabletrivia:a").size();
  for (const std::string_view source :
       {"nullabletrivia:a b", "nullabletrivia:a  b"}) {
    const auto r = read_clean(parser, source);
    const auto* const root = r.valueAs<ttrivia::ast::Node>();
    const auto* const empty =
        root != nullptr && root->body.size() == 1 ? root->body[0] : nullptr;
    CHECK(empty != nullptr && empty->parent == root &&
          empty->body.size() == 2 && empty->body[0] != nullptr &&
          empty->body[1] != nullptr && empty->body[0]->parent == empty &&
          empty->body[1]->parent == empty && empty->body[0]->body.empty() &&
          empty->body[1]->body.empty() && r.nodes().size() == 4);

    unsigned hidden = 0;
    for (cursiv::NodeId i = 0; i < r.cst().size(); ++i) {
      const auto& node = r.cst()[i];
      if (!node.isHidden()) {
        // An empty rule stands behind the trivia read before it.
        CHECK(node.begin != node.end || node.begin == source.size() - 1);
        continue;
      }
      ++hidden;
      CHECK(node.subtreeSize == 1 && node.begin == gap &&
            node.end == source.size() - 1);
    }
    CHECK(hidden == 1);
    CHECK(cursiv::test::detail::tree_fault(r, source).empty());
  }
}

// An empty rule closed on a token a repair drops stands before that token, and
// so does the end of the rule around it.
void an_empty_rule_stands_before_a_dropped_token(const cursiv::Parser& parser) {
  const std::string_view source = "closedearly:a  );a;";
  const auto dropped = source.find(')');
  const auto r = parser.parse(source, cursiv::kNoCancel);
  CHECK(r.diagnostics.size() == 1 &&
        r.diagnostics[0].kind == cursiv::DiagnosticKind::Deleted &&
        r.diagnostics[0].begin == dropped);
  const auto* const root = r.valueAs<ttrivia::ast::Node>();
  CHECK(root != nullptr && root->body.size() == 2);
  if (root == nullptr || root->body.size() != 2) return;
  const auto& cst = r.cst();
  const auto after = cst.leafAfter(dropped);
  CHECK(cst[after].element() == cursiv::kSkippedElement);
  // The item ends the records before it: its word, the blanks, its empty rule.
  const auto& item = cst[after - 1];
  CHECK(item.end == dropped && item.subtreeSize == 4);
  CHECK(cst[after - 2].begin == dropped && cst[after - 3].isHidden());
  CHECK(cursiv::test::detail::tree_fault(r, source).empty());
}

// Blanks read on past a run's last byte: a splice, and a continuation whose
// first byte may also begin a word. Every gap reads the same, at the end of a
// run or not, and completion crosses it too.
void a_run_of_blanks_reads_on_from_its_last_byte(const cursiv::Parser& p) {
  const std::pair<std::string_view, std::size_t> cases[] = {
      {"spliced:a b", 2},           {"spliced:a   b", 2},
      {"spliced:a \\\n b", 2},      {"spliced:a\\\nb", 2},
      {"spliced:a \\\n \\\n b", 2}, {"spliced:a   _\n b", 2},
      {"spliced:a _b", 2},          {"spliced:a   _b _c", 3},
      {"spliced:a   _", 2},         {"spliced:a \\", 2},
      {"spliced:a \\ b", 3},        {"spliced:a   \\\\\n b", 3},
  };
  for (const auto& [text, items] : cases) {
    const auto r = read_clean(p, text);
    // A continuation read as a word would leave a clean document with one more.
    const auto* const root = r.valueAs<ttrivia::ast::Node>();
    CHECK(root != nullptr && root->body.size() == items);
  }
  // A choice that reads on across such a gap.
  for (const std::string_view text :
       {"forked:a b !", "forked:a b ?", "forked:a _\n b !",
        "forked:a   _\n b ?", "forked:a \\\n b !", "forked:a \\\n \\\n b ?"})
    read_clean(p, text);
  // Behind any of those gaps, the next word.
  for (const std::string_view text :
       {"spliced:a <|>", "spliced:a   <|>", "spliced:a \\\n <|>",
        "spliced:a _\n <|>"})
    check_offers(p, text, {"ID", "\\"});
}

// A caret in a gap answers for what is typed there: in a continuation's blanks
// a word reads, behind its `_` it joins it, and behind a note's opener it goes
// on the note.
void a_caret_answers_for_what_is_typed_in_a_gap(const cursiv::Parser& parser) {
  for (const std::string_view text :
       {"spliced:a <|>  _\n b", "spliced:a  <|> _\n b", "spliced:a   <|>_\n b",
        "spliced:a   _\n<|> b", "spliced:a   _\n <|>b"})
    check_offers(parser, text, {"ID", "\\"});
  for (const std::string_view text :
       {"spliced:a   _<|>\n b", "spliced:a \\<|>\n b", "noted:a #<|>",
        "noted:a #<|>b c", "noted:a #b<|> c", "noted:a #<|># c",
        "noted:a %<|>1 c", "noted:a @<|>é c", "noted:a @<|>𐐀 c"})
    check_offers(parser, text, {});
  // The line above is completed by the parse: the next item can start here.
  check_offers(parser, "paired:a\n/*x*/<|>", {"ID"});
  check_offers(parser, "noted:<|>", {"ID", "later"});
  check_offers(parser, "noted:a  <|> c", {"ID", "later"});
  check_offers(parser, "noted:a <|>#", {"ID"});
  check_offers(parser, "noted:a #b <|>c", {"ID"});
  check_offers(parser, "paired:a /*x*/<|>", {"="});
  check_offers(parser, "lined:a  <|> \nb\n", {"\n"});
}

// A scalar a name and a blank both spell, in each role, and the names around it
// that no competitor reads. A position where only one is taken reads that one,
// and where both are the text past it decides.
void a_tie_stands_only_behind_its_first_byte(const cursiv::Parser& p) {
  const std::string bom = "\xef\xbb\xbf";
  const struct {
    std::string text;
    std::vector<std::string> names;
  } cases[] = {
      {"doubled:a;b;", {"a", "b"}},
      {"doubled:" + bom + "a;", {bom + "a"}},
      {"doubled:a" + bom + ";", {"a" + bom}},
      {"doubled:a " + bom + ";", {"a"}},
      {"doubled:" + bom + ";", {bom}},
      {"doubled:a;" + bom + " b;", {"a", "b"}},
      {"doubled:a;" + bom + bom + "b ;", {"a", bom + bom + "b"}},
      {"doubled:a; " + bom + bom + "b ;", {"a", "b"}},
  };
  for (const auto& sample : cases) {
    const auto r = read_clean(p, sample.text);
    std::vector<std::string> names;
    if (const auto* const root = r.valueAs<ttrivia::ast::Node>();
        root != nullptr)
      for (const auto* const item : root->body) names.emplace_back(item->name);
    if (names != sample.names) show_text("other names", sample.text);
    CHECK(names == sample.names);
  }
}

// A terminal the winner beats is a competitor where a state takes it, though it
// is a trivia elsewhere.
void a_trivia_taken_as_a_token_stays_a_candidate(const cursiv::Parser& p) {
  for (const std::string_view text : {"both:a\n!", "both:a\n?", "both:a \n !",
                                      "bothlines:a\nb", "bothlines:a b"})
    read_clean(p, text);
}

// A token only a condition names does not hide the trivia it begins with.
void a_token_only_named_leaves_the_trivia(const cursiv::Parser& p) {
  for (const std::string_view text :
       {"named:a;", "named:a#1;", "named:a#1!;", "named:a#1#1!;"})
    read_clean(p, text);
  rejects(p, "named:a!;");
}

// A region that ends on items the text leaves out hands the blank behind it
// to the region that called it.
void a_region_end_leaves_the_blank_to_its_caller(const cursiv::Parser& parser) {
  for (const std::string_view text :
       {"ending:opt ! ;", "ending:opt !? ;", "ending:rep ! ;",
        "ending:rep !?? ;", "ending:any ! ;", "ending:any ?! ;"})
    read_clean(parser, text);
  // A blank inside the region is still none of its own: each is dropped, and
  // the closer written stays.
  rejects(parser, "ending:opt ! ? ;");
  constexpr std::string_view blanks = "ending:rep ! ? ? ? ;";
  const cursiv::ParseResult r = parser.parse(blanks, cursiv::kNoCancel);
  CHECK(
      r.accepted && r.diagnostics.size() == 3 &&
      std::ranges::all_of(r.diagnostics, [&](const cursiv::ParseDiagnostic& d) {
        return d.kind == cursiv::DiagnosticKind::Deleted &&
               d.end == d.begin + 1 && blanks[d.begin] == ' ';
      }));
}

// Each comment left open is skipped as the trivia it would be, however many
// the text holds.
void each_open_comment_is_skipped(const cursiv::Parser& parser) {
  constexpr std::size_t kComments = 64;
  std::string text = "ranked:";
  for (std::size_t i = 0; i < kComments; ++i) text += "a /* x\nb c d\n";
  const cursiv::ParseResult r = parser.parse(text, cursiv::kNoCancel);
  std::size_t skipped = 0;
  for (const cursiv::ParseDiagnostic& d : r.diagnostics)
    if (d.kind == cursiv::DiagnosticKind::Replaced) ++skipped;
  CHECK(skipped == kComments && r.diagnostics.size() == kComments);
}

// Behind the newline of a bracketed list, a caret is offered the closer and
// another word, and no end of the statement.
void a_newline_between_delimiters_is_a_blank_to_the_caret(
    const cursiv::Parser& parser) {
  for (const std::string_view text :
       {"bracket:a (b\n c)\n", "bracket:a [b\n c]\n", "bracket:a {b\n c}\n"})
    read_clean(parser, text);
  check_offers(parser, "bracket:a (b\n<|> c)\n", {")", "ID"});
  check_offers(parser, "bracket:a [b\n<|> c]\n", {"ID", "]"});
  check_offers(parser, "bracket:a {b\n<|> c}\n", {"ID", "}"});
}

}  // namespace

void run(const cursiv::Parser& parser) {
  a_caret_answers_for_what_is_typed_in_a_gap(parser);
  an_open_comment_is_skipped_where_it_is_trivia(parser);
  two_ignored_terminals_may_read_one_text(parser);
  a_blank_keeps_its_head_refusal(parser);
  a_sign_is_read_where_a_longer_operator_stands(parser);
  a_run_of_blanks_reads_on_from_its_last_byte(parser);
  a_tie_stands_only_behind_its_first_byte(parser);
  a_trivia_taken_as_a_token_stays_a_candidate(parser);
  a_token_only_named_leaves_the_trivia(parser);
  each_open_comment_is_skipped(parser);
  a_region_head_is_its_callers(parser);
  a_region_end_leaves_the_blank_to_its_caller(parser);
  an_implied_condition_reads_the_trivia_of_its_place(parser);
  a_tight_shift_leaves_a_spaced_token_implied(parser);
  empty_rules_keep_hidden_trivia_once(parser);
  an_empty_rule_stands_before_a_dropped_token(parser);
  a_newline_between_delimiters_is_a_blank_to_the_caret(parser);
}

}  // namespace trivia_cases

namespace implied_tag_cases {

// The text an implied token's condition reads lexes whole wherever the token
// may be implied: `?>` closes the statement, and is never taken as a `?`.

namespace {

void spell(const timpliedtag::ast::Stmt& stmt, std::string& out) {
  out += stmt.head;
  if (stmt.args.empty()) return;
  out += '(';
  for (std::size_t i = 0; i < stmt.args.size(); ++i) {
    if (i != 0) out += ',';
    spell(*stmt.args[i], out);
  }
  out += ')';
}

// Reads the text in each form of the closing tag.
void check(const cursiv::Parser& parser, std::string_view text,
           std::string_view expected) {
  for (const std::string form :
       {"implied:", "implied:named:", "implied:apart:"}) {
    const std::string source = form + std::string(text);
    const cursiv::ParseResult r = parser.parse(source, cursiv::kNoCancel);
    const auto* const doc = r.valueAs<timpliedtag::ast::Doc>();
    std::string got;
    if (!clean(r) || doc == nullptr) {
      got = "<refused>";
    } else {
      for (const auto* const stmt : doc->body) {
        if (!got.empty()) got += ' ';
        spell(*stmt, got);
      }
    }
    same_text(source, got, expected);
  }
}

void a_closing_tag_ends_the_statement_before_it(const cursiv::Parser& parser) {
  check(parser, "<? a ?>", "a");
  check(parser, "<? a ? b : c ?>", "a(b,c)");
  check(parser, "<? a; b ?>", "a b");
  check(parser, "<? a b ?>", "<refused>");
}

}  // namespace

void run(const cursiv::Parser& parser) {
  a_closing_tag_ends_the_statement_before_it(parser);
}

}  // namespace implied_tag_cases

namespace region_cases {

// The gap in front of a region's first token and the gap behind its last are
// the caller's, which skips newlines; the region skips spaces and tabs only,
// so a newline between its tokens is refused.

namespace {

void spell(const tregion::ast::Item& item, std::string& out) {
  if (const auto* const pair = cursiv::ast_cast<tregion::ast::Pair>(&item)) {
    out += pair->key;
    if (!pair->value.empty()) {
      out += '=';
      out += pair->value;
    }
    return;
  }
  const auto& group = static_cast<const tregion::ast::Group&>(item);
  out += group.kind;
  out += '(';
  for (std::size_t i = 0; i < group.items.size(); ++i) {
    if (i != 0) out += ',';
    spell(*group.items[i], out);
  }
  out += ')';
}

void check(const cursiv::Parser& parser, std::string_view text,
           std::string_view expected) {
  // The AST holds views into the text it was read from: keep it alive.
  const std::string source = "region:" + std::string(text);
  const cursiv::ParseResult r = parser.parse(source, cursiv::kNoCancel);
  const auto* const root = r.valueAs<tregion::ast::Group>();
  std::string got;
  if (clean(r) && root != nullptr)
    spell(*root, got);
  else
    got = "<refused>";
  same_text(source, got, expected);
}

void a_newline_stands_around_a_region(const cursiv::Parser& parser) {
  // First in an arm of a choice that a loop repeats, on its first iteration and
  // on later ones, behind a region and behind a group.
  check(parser, "{\na b\n{\nc 1\n}\n2 d\ne f\n}\n", "({(a=b,{(c=1),2=d,e=f))");
  check(parser, "{ a b }", "({(a=b))");
  // The whole body of a loop.
  check(parser, "[\nx = y\nz=w\n]", "([(x=y,z=w))");
  // First in a sequence, at the head of the document, with a newline behind.
  check(parser, "\na = b\n;\nc=d;", "(;(a=b),;(c=d))");
  check(parser, "\t\n x \t= y \n ;\n", "(;(x=y))");
  // An arm of a choice no loop repeats, last in the document.
  check(parser, "?\na 1\n", "(?(a=1))");
  check(parser, "?\n{\n1 2\n}", "(?({(1=2)))");
  // A region that opens on a loop, with items and without.
  check(parser, "<\na b>\n", "(<(a,b))");
  check(parser, "<\n>", "(<())");
}

void a_newline_is_refused_inside_a_region(const cursiv::Parser& parser) {
  for (const std::string_view text :
       {"{ a\nb }", "{\n1\n2\n}", "[ x\n= y ]", "[ x =\ny ]", "a\n= b ;",
        "a = b\n;\nc\n= d;", "? a\n1", "<a\nb>", "<a\n>"})
    check(parser, text, "<refused>");
}

}  // namespace

void run(const cursiv::Parser& parser) {
  a_newline_stands_around_a_region(parser);
  a_newline_is_refused_inside_a_region(parser);
}

}  // namespace region_cases

namespace leading_cases {

// On the shape of a map file: a newline or a comment in front of a key, after
// a brush, is the entity's trivia; between a key and its value only blanks
// other than a newline stand.

namespace {

// The pairs of a document's one entity, then `{}` for each of its brushes.
std::string entity_of(const cursiv::ParseResult& r) {
  const auto* const doc = r.valueAs<tleading::ast::Document>();
  if (doc == nullptr || doc->entities.size() != 1) return "<none>";
  std::string out;
  for (const auto* const pair : doc->entities[0]->keyvalues)
    out += std::string(pair->key) + '=' + std::string(pair->value) + ' ';
  for (std::size_t i = 0; i < doc->entities[0]->brushes.size(); ++i)
    out += "{}";
  return out;
}

bool replaced(const cursiv::ParseDiagnostic& d, cursiv::TextOffset begin,
              cursiv::TextOffset end) {
  return d.kind == cursiv::DiagnosticKind::Replaced && d.begin == begin &&
         d.end == end;
}

void a_newline_stands_around_a_pair_and_never_inside(
    const cursiv::Parser& parser) {
  const auto reflection = ttrivia::generated::Lr::createAstReflection();
  const std::pair<std::string_view, std::string_view> cases[] = {
      {"leading:{ \"a\" \"b\" }\n", "a=b "},
      {"leading:{\n\"a\" \"b\"\n}\n", "a=b "},
      {"leading:{\n// caller comment\n\"a\" \"b\"\n}\n", "a=b "},
      {"leading:{\n{\n}\n\"a\" \"b\"\n}\n", "a=b {}"},
      {"leading:{ \"a\"\r\"b\" }\n", "a=b "},
  };
  for (const auto& [source, entity] : cases) {
    const auto r = read_clean(parser, source);
    same_text(source, entity_of(r), entity);
    CHECK(r.cst().text() == source);
    if (r.value != nullptr) check_tree(*reflection, r.cst(), *r.value, nullptr);
  }
  rejects(parser, "leading:{ \"a\"\n\"b\" }\n");
  rejects(parser, "leading:{ \"a\" // not allowed here\n\"b\" }\n");
}

// A missing closing quote takes the value's opener; two take one repair each.
void a_missing_closing_quote_is_repaired_alone(const cursiv::Parser& parser) {
  constexpr std::string_view text =
      "leading:{ \"key \"\nvalue\" \"b\" \"2\" \"c\" \"3\" }\n";
  const auto r = parser.parse(text, cursiv::kNoCancel);
  CHECK(r.accepted && r.diagnostics.size() == 1 &&
        replaced(r.diagnostics[0], 10, 14));
  same_text(text, entity_of(r), "=\nvalue b=2 c=3 ");

  constexpr std::string_view twice =
      "leading:{ \"key \"\nvalue\" \"b\" \"2\" \"c\" \"3\" \"d \"\nend\" \"e\" "
      "\"5\" }\n";
  const auto both = parser.parse(twice, cursiv::kNoCancel);
  CHECK(both.accepted && both.diagnostics.size() == 2);
}

void a_stray_quote_leaves_the_pairs_after_it(const cursiv::Parser& parser) {
  constexpr std::string_view unquoted =
      "leading:{ \"a\" hello world\"\n \"b\" \"2\"\n \"c\" \"3\" }\n";
  const auto r = parser.parse(unquoted, cursiv::kNoCancel);
  CHECK(r.accepted && r.diagnostics.size() == 1 &&
        replaced(r.diagnostics[0], 14, 26));
  same_text(unquoted, entity_of(r), "a= b=2 c=3 ");

  constexpr std::string_view doubled =
      "leading:{ \"a\" \"\"€\"\n \"b\" \"2\"\n \"c\" \"3\" }\n";
  const auto dropped = parser.parse(doubled, cursiv::kNoCancel);
  CHECK(dropped.accepted && dropped.diagnostics.size() == 1 &&
        dropped.diagnostics[0].kind == cursiv::DiagnosticKind::Deleted &&
        dropped.diagnostics[0].begin == 14 && dropped.diagnostics[0].end == 15);
  same_text(doubled, entity_of(dropped), "a=€ b=2 c=3 ");
}

}  // namespace

void run(const cursiv::Parser& parser) {
  a_newline_stands_around_a_pair_and_never_inside(parser);
  a_missing_closing_quote_is_repaired_alone(parser);
  a_stray_quote_leaves_the_pairs_after_it(parser);
}

}  // namespace leading_cases

namespace lines_cases {

// A block's last entry reads no newline: the one in front of `end` is trivia
// to it, though a member on the next line reads it. The implied tags of this
// suite build its LR table with the lookaheads of each caller apart.

namespace {

void a_block_ends_before_its_newline(const cursiv::Parser& parser) {
  const std::pair<std::string_view, std::size_t> cases[] = {
      {"lines:when\nb -> a\nelse -> a\nend", 1},
      {"lines:when\nelse -> a = b\nend\nx", 2},
      {"lines:when\nelse -> a\n.b\nend", 1},
  };
  for (const auto& [source, statements] : cases) {
    const auto r = read_clean(parser, source);
    const auto* const lines = r.valueAs<tunary::ast::Lines>();
    CHECK(lines != nullptr && lines->items.size() == statements);
  }
}

// Set back out of a bracket, a repair counts the brackets as they stand there:
// the missing `{` is found before the word that `}` follows.
void a_repair_before_a_bracket_counts_it_once(const cursiv::Parser& parser) {
  const cursiv::ParseResult r =
      parser.parse("lines:a [ a } ]", cursiv::kNoCancel);
  CHECK(r.diagnostics.size() == 1 &&
        r.diagnostics[0].kind == cursiv::DiagnosticKind::Inserted &&
        r.diagnostics[0].begin == 9);
}

}  // namespace

void run(const cursiv::Parser& parser) {
  a_block_ends_before_its_newline(parser);
  a_repair_before_a_bracket_counts_it_once(parser);
}

}  // namespace lines_cases

int main() {
  const auto parser = ttrivia::generated::Lr::createParser();
  trivia_cases::run(*parser);
  implied_tag_cases::run(*parser);
  region_cases::run(*parser);
  leading_cases::run(*parser);
  lines_cases::run(*parser);
  return cursiv::test::report("Trivia_integration_test");
}
