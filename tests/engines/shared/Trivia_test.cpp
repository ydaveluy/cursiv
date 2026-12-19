#include <algorithm>
#include <cstdio>
#include <string>
#include <string_view>
#include <vector>

#include "cursiv/Check.hpp"
#include "cursiv/grammar/NextFeature.hpp"
#include "cursiv/parser/Parser.hpp"
#include "cursiv/syntax-tree/ParseResult.hpp"
#include "engines/shared/CaretOffers.hpp"
#include "engines/shared/Checks.hpp"
#include "engines/shared/CstAudit.hpp"
#include "engines/shared/TriviaGrammar.hpp"
#include "trivialr/generated/Lr/Module.hpp"

namespace trivia_cases {

// Trivia: two ignored terminals reading one text are no tie,
// a blank keeps the refusal at its head, and a terminal read as trivia is no
// bracket of the indentation.

namespace {

void two_ignored_terminals_may_read_one_text(const cursiv::Parser& parser,
                                             std::string_view mode) {
  const std::string source = std::string(mode) + "a  b \t c";
  const cursiv::ParseResult r = parser.parse(source, cursiv::kNoCancel);
  const auto* const root = r.valueAs<ttrivia::ast::Node>();
  CHECK(r.accepted && r.diagnostics.empty() && root != nullptr);
  CHECK(root != nullptr && root->body.size() == 3);
}

// A blank that refuses two tabs at its head reads them inside it, and two
// that would open it are refused, however the lexer crosses blanks.
void a_blank_keeps_its_head_refusal(const cursiv::Parser& parser) {
  const cursiv::ParseResult inside =
      parser.parse("refusing:a \t\t b\tc", cursiv::kNoCancel);
  const auto* const root = inside.valueAs<ttrivia::ast::Node>();
  CHECK(inside.accepted && inside.diagnostics.empty() && root != nullptr);
  CHECK(root != nullptr && root->body.size() == 3);
  for (const std::string_view text : {"refusing:a\t\tb", "refusing:\t\ta"}) {
    const cursiv::ParseResult opening = parser.parse(text, cursiv::kNoCancel);
    CHECK(!opening.accepted || !opening.diagnostics.empty());
  }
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
    if (!spans)
      std::printf("  %.*s\n", static_cast<int>(sample.text.size()),
                  sample.text.data());
    CHECK(spans);
  }
}

// The trivia in front of a region's first token is its caller's, which skips
// none here; the region's own blanks stand between its tokens and before its
// `eof`.
void a_region_head_is_its_callers(const cursiv::Parser& parser) {
  for (const std::string_view text :
       {"tied: a", "tied: ", "ranked: a", "bracketed: a", "refusing: a"}) {
    const cursiv::ParseResult r = parser.parse(text, cursiv::kNoCancel);
    CHECK(!r.accepted || !r.diagnostics.empty());
  }
  for (const std::string_view text : {"tied:a", "tied:a b ", "tied:"}) {
    const cursiv::ParseResult r = parser.parse(text, cursiv::kNoCancel);
    CHECK(r.accepted && r.diagnostics.empty());
  }
}

// An implied token's condition reads the trivia of the place it stands in, so
// a comment a region skips stands in no way there.
void an_implied_condition_reads_the_trivia_of_its_place(
    const cursiv::Parser& parser) {
  for (const std::string_view text :
       {"twice:k x y t k x y e", "twice:k x y t k x /*c*/ y e"}) {
    const cursiv::ParseResult r = parser.parse(text, cursiv::kNoCancel);
    CHECK(r.accepted && r.diagnostics.empty());
  }
}

// An implied token takes the trivia that a tight token, or a region of blanks,
// refuses beside it, however the pair is written; a token they take blocks it.
// A rule that a tight and a spaced token both follow reads each of them.
void a_tight_shift_leaves_a_spaced_token_implied(const cursiv::Parser& parser) {
  const struct {
    std::string_view text, name, rule;
  } cases[] = {{"xy", "x", "xy"},
               {"x y", "y", "y"},
               {"x;y", "y", "y"},
               {"x ; y", "y", "y"}};
  const auto check = [&](const std::string& source, std::string_view name) {
    const cursiv::ParseResult r = parser.parse(source, cursiv::kNoCancel);
    const auto* pair = r.valueAs<ttrivia::ast::Node>();
    if (pair != nullptr && pair->body.size() == 1) pair = pair->body.front();
    const bool ok = r.accepted && r.diagnostics.empty() && pair != nullptr &&
                    pair->name == name;
    if (!ok) std::printf("  %s\n", source.c_str());
    CHECK(ok);
  };
  for (const auto& sample : cases) {
    for (const std::string_view mode : {"tightfirst:", "spacedfirst:"})
      check(std::string(mode) + std::string(sample.text), sample.name);
    check("rules:" + std::string(sample.text), sample.rule);
    for (const std::string_view end : {" !", " ?"})
      check("ahead:a " + std::string(sample.text) + std::string(end),
            sample.name);
  }
  for (const auto& [text, name] :
       {std::pair<std::string_view, std::string_view>{"qxy", "y"},
        {"qx z", "z"},
        {"qxz", "z"},
        {"qx;y!", "!"}})
    check("shared:" + std::string(text), name);
  for (const auto& [text, name] :
       {std::pair<std::string_view, std::string_view>{"xy", "x"},
        {"x y", "x"},
        {"x\ny", "y"},
        {"x\n;y", "y"}})
    check("lineend:" + std::string(text), name);
  for (const auto& [text, name] :
       {std::pair<std::string_view, std::string_view>{"xy", "x"},
        {"xy ?", "?"},
        {"x y", "y"},
        {"x;y", "y"}})
    check("twins:" + std::string(text), name);
  for (const auto& [text, name] :
       {std::pair<std::string_view, std::string_view>{"xy", "x"},
        {"x y", "y"},
        {"x y !", "!"},
        {"x,y !", "!"}})
    check("implieds:" + std::string(text), name);
}

void empty_rules_keep_hidden_trivia_once(const cursiv::Parser& parser) {
  constexpr std::string_view mode = "nullabletrivia:";
  for (const std::string_view text : {"a b", "a  b"}) {
    const std::string source = std::string(mode) + std::string(text);
    const cursiv::ParseResult r = parser.parse(source, cursiv::kNoCancel);
    CHECK(r.accepted && r.diagnostics.empty() &&
          r.error == cursiv::AstBuildError::None);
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
      CHECK(node.subtreeSize == 1 && node.begin == mode.size() + 1 &&
            node.end == source.size() - 1);
    }
    CHECK(hidden == 1);
    bool ordered = true;
    checks::audit_cst_structure(r, source, [&](const char* breach) {
      std::printf("  %s: %s\n", source.c_str(), breach);
      ordered = false;
    });
    CHECK(ordered);
  }
}

}  // namespace

// Blanks read on past a run's last byte: a splice, and a continuation whose
// first byte may also begin a word. Every gap reads the same, at the end of a
// run or not, and completion crosses it too.
void a_run_of_blanks_reads_on_from_its_last_byte(const cursiv::Parser& p) {
  const struct {
    std::string_view text;
    std::size_t items;
    bool clean;
  } cases[] = {
      {"spliced:a b", 2, true},           {"spliced:a   b", 2, true},
      {"spliced:a \\\n b", 2, true},      {"spliced:a\\\nb", 2, true},
      {"spliced:a \\\n \\\n b", 2, true}, {"spliced:a   _\n b", 2, true},
      {"spliced:a _b", 2, true},          {"spliced:a   _b _c", 3, true},
      {"spliced:a   _", 2, true},         {"spliced:a \\", 2, true},
      {"spliced:a \\ b", 3, true},        {"spliced:a   \\\\\n b", 3, true},
  };
  for (const auto& sample : cases) {
    const std::string source(sample.text);
    const cursiv::ParseResult r = p.parse(source, cursiv::kNoCancel);
    const bool clean = r.accepted && r.diagnostics.empty();
    CHECK(clean == sample.clean);
    if (clean != sample.clean) std::printf("  %s\n", source.c_str());
    // A continuation read as a word would leave a clean document with one more.
    const auto* const root = r.valueAs<ttrivia::ast::Node>();
    if (sample.clean)
      CHECK(root != nullptr && root->body.size() == sample.items);
  }
  // A choice that reads on across such a gap.
  for (const std::string_view text :
       {"forked:a b !", "forked:a b ?", "forked:a _\n b !",
        "forked:a   _\n b ?", "forked:a \\\n b !", "forked:a \\\n \\\n b ?"}) {
    const std::string source(text);
    const cursiv::ParseResult r = p.parse(source, cursiv::kNoCancel);
    CHECK(r.accepted && r.diagnostics.empty());
    if (!r.accepted || !r.diagnostics.empty())
      std::printf("  %s\n", source.c_str());
  }
  // Behind any of those gaps, the next word.
  for (const std::string_view text :
       {"spliced:a ", "spliced:a   ", "spliced:a \\\n ", "spliced:a _\n "}) {
    const std::string source(text);
    const cursiv::ParseResult r = p.parse(source, cursiv::kNoCancel);
    std::vector<cursiv::NextFeature> next;
    const auto at = static_cast<cursiv::TextOffset>(source.size());
    p.nextFeaturesAt(r.cst(), at, at, next, cursiv::kNoCancel);
    CHECK(!next.empty());
  }
}

// A caret in a gap answers for what is typed there: in a continuation's blanks
// a word reads, behind its `_` it joins it, and behind a note's opener it goes
// on the note.
void a_caret_answers_for_what_is_typed_in_a_gap(const cursiv::Parser& parser) {
  using Offers = std::vector<std::string>;
  const Offers none;
  const Offers word{"ID"};
  const Offers both{"ID", "later"};
  const Offers item{"ID", "\\"};
  const Offers closes{"!"};
  const Offers equals{"="};
  const Offers ended{"\n"};
  const struct {
    std::string_view text;
    cursiv::TextOffset at;
    const Offers& offers;
  } cases[] = {
      {"spliced:a   _\n b", 10, item}, {"spliced:a   _\n b", 11, item},
      {"spliced:a   _\n b", 12, item}, {"spliced:a   _\n b", 13, none},
      {"spliced:a   _\n b", 14, item}, {"spliced:a   _\n b", 15, item},
      {"spliced:a \\\n b", 11, none},  {"noted:", 6, both},
      {"noted:a #", 8, word},          {"noted:a #", 9, none},
      {"noted:a #b c", 9, none},       {"noted:a #b c", 10, none},
      {"noted:a #b c", 11, word},      {"noted:a ## c", 9, none},
      {"noted:a %1 c", 9, none},       {"noted:a @é c", 9, none},
      {"noted:a @𐐀 c", 9, none},       {"inside:#!", 8, closes},
      {"paired:a /*x*/", 14, equals},  {"paired:a\n/*x*/", 14, none},
      {"noted:a   c", 9, both},        {"lined:a   \nb\n", 9, ended},
  };
  for (const auto& sample : cases) {
    const std::string source(sample.text);
    const Offers got = caret_offers::offered(parser, source, sample.at);
    CHECK(got == sample.offers);
    if (got != sample.offers) {
      std::printf("  %s at %u: got", source.c_str(), sample.at);
      for (const std::string& offer : got) std::printf(" [%s]", offer.c_str());
      std::printf(", expected");
      for (const std::string& offer : sample.offers)
        std::printf(" [%s]", offer.c_str());
      std::printf("\n");
    }
  }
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
    const cursiv::ParseResult r = p.parse(sample.text, cursiv::kNoCancel);
    const bool clean = r.accepted && r.diagnostics.empty();
    CHECK(clean);
    if (!clean) std::printf("  %s\n", sample.text.c_str());
    std::vector<std::string> names;
    if (const auto* const root = r.valueAs<ttrivia::ast::Node>();
        root != nullptr)
      for (const auto* const item : root->body) names.emplace_back(item->name);
    CHECK(names == sample.names);
    if (names != sample.names)
      std::printf("  %s: %zu names\n", sample.text.c_str(), names.size());
  }
}

// A terminal the winner beats is a competitor where a state takes it, though it
// is a trivia elsewhere.
void a_trivia_taken_as_a_token_stays_a_candidate(const cursiv::Parser& p) {
  for (const std::string_view text : {"both:a\n!", "both:a\n?", "both:a \n !",
                                      "bothlines:a\nb", "bothlines:a b"}) {
    const cursiv::ParseResult r = p.parse(text, cursiv::kNoCancel);
    const bool clean = r.accepted && r.diagnostics.empty();
    CHECK(clean);
    if (!clean) std::printf("  %s\n", std::string(text).c_str());
  }
}

// A region that ends on items the text leaves out hands the blank behind it
// to the region that called it.
void a_region_end_leaves_the_blank_to_its_caller(const cursiv::Parser& parser) {
  for (const std::string_view text :
       {"ending:opt ! ;", "ending:opt !? ;", "ending:rep ! ;",
        "ending:rep !?? ;", "ending:any ! ;", "ending:any ?! ;"}) {
    const cursiv::ParseResult r = parser.parse(text, cursiv::kNoCancel);
    const bool clean = r.accepted && r.diagnostics.empty();
    CHECK(clean);
    if (!clean) std::printf("  %s\n", std::string(text).c_str());
  }
  // A blank inside the region is still none of its own: each is dropped, and
  // the closer written stays.
  const cursiv::ParseResult inside =
      parser.parse("ending:opt ! ? ;", cursiv::kNoCancel);
  CHECK(!inside.accepted || !inside.diagnostics.empty());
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

void run() {
  const auto parser = ttrivia::generated::Lr::createParser();
  a_caret_answers_for_what_is_typed_in_a_gap(*parser);
  an_open_comment_is_skipped_where_it_is_trivia(*parser);
  two_ignored_terminals_may_read_one_text(*parser, "tied:");
  two_ignored_terminals_may_read_one_text(*parser, "ranked:");
  a_blank_keeps_its_head_refusal(*parser);
  a_run_of_blanks_reads_on_from_its_last_byte(*parser);
  a_tie_stands_only_behind_its_first_byte(*parser);
  a_trivia_taken_as_a_token_stays_a_candidate(*parser);
  each_open_comment_is_skipped(*parser);
  a_region_head_is_its_callers(*parser);
  a_region_end_leaves_the_blank_to_its_caller(*parser);
  an_implied_condition_reads_the_trivia_of_its_place(*parser);
  a_tight_shift_leaves_a_spaced_token_implied(*parser);
  empty_rules_keep_hidden_trivia_once(*parser);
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

std::string_view prefix;

std::string read(const cursiv::Parser& parser, std::string_view text) {
  const std::string source = std::string(prefix) + std::string(text);
  const cursiv::ParseResult r = parser.parse(source, cursiv::kNoCancel);
  const auto* const doc = r.valueAs<timpliedtag::ast::Doc>();
  if (!r.accepted || !r.diagnostics.empty() || doc == nullptr)
    return "<refused>";
  std::string out;
  for (const auto* const stmt : doc->body) {
    if (!out.empty()) out += ' ';
    spell(*stmt, out);
  }
  return out;
}

const char* form = "";

void check(const cursiv::Parser& parser, std::string_view text,
           std::string_view expected) {
  const std::string got = read(parser, text);
  same_text(form, text, got, expected);
}

void a_closing_tag_ends_the_statement_before_it(const cursiv::Parser& parser) {
  check(parser, "<? a ?>", "a");
  check(parser, "<? a ? b : c ?>", "a(b,c)");
  check(parser, "<? a; b ?>", "a b");
  check(parser, "<? a b ?>", "<refused>");
}

}  // namespace

void run() {
  const struct {
    const char* prefix;
    const char* name;
  } forms[] = {{"implied:", "Spelled"},
               {"implied:named:", "Named"},
               {"implied:apart:", "Apart"}};
  const auto parser = ttrivia::generated::Lr::createParser();
  for (const auto& entry : forms) {
    prefix = entry.prefix;
    form = entry.name;
    a_closing_tag_ends_the_statement_before_it(*parser);
  }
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
  std::string got = "<refused>";
  if (r.accepted && r.diagnostics.empty() && !r.cst().recovered() &&
      root != nullptr) {
    got.clear();
    spell(*root, got);
  }
  same_text("Lr", text, got, expected);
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

void run() {
  const auto parser = ttrivia::generated::Lr::createParser();
  a_newline_stands_around_a_region(*parser);
  a_newline_is_refused_inside_a_region(*parser);
}

}  // namespace region_cases

namespace leading_cases {

// On the shape of a map file: a newline or a comment in front of a key, after
// a brush, is the entity's trivia; between a key and its value only blanks
// other than a newline stand.

namespace {

void read(const cursiv::Parser& parser) {
  const struct {
    const char* label;
    std::string_view source;
    bool clean;
    std::size_t brushes;
  } cases[] = {
      {"same line", "{ \"a\" \"b\" }\n", true, 0},
      {"newline before the key", "{\n\"a\" \"b\"\n}\n", true, 0},
      {"comment before the key", "{\n// caller comment\n\"a\" \"b\"\n}\n", true,
       0},
      {"newline after a brush", "{\n{\n}\n\"a\" \"b\"\n}\n", true, 1},
      {"return between key and value", "{ \"a\"\r\"b\" }\n", true, 0},
      {"newline between key and value", "{ \"a\"\n\"b\" }\n", false, 0},
      {"comment between key and value",
       "{ \"a\" // not allowed here\n\"b\" }\n", false, 0},
  };
  for (const auto& sample : cases) {
    const std::string source = "leading:" + std::string(sample.source);
    const cursiv::ParseResult r = parser.parse(source, cursiv::kNoCancel);
    const bool clean =
        r.accepted && !r.cst().recovered() && r.diagnostics.empty();
    const auto* const doc = cursiv::ast_cast<tleading::ast::Document>(r.value);
    const auto* const entity = doc != nullptr && doc->entities.size() == 1
                                   ? doc->entities[0]
                                   : nullptr;
    bool shape = entity != nullptr && entity->parent == doc &&
                 entity->keyvalues.size() == 1 &&
                 entity->brushes.size() == sample.brushes &&
                 r.cst().text() == source;
    if (shape) {
      const auto* const kv = entity->keyvalues[0];
      shape = kv->parent == entity && kv->key == "a" && kv->value == "b";
      for (const auto* const brush : entity->brushes)
        shape = shape && brush->parent == entity;
    }
    const bool ok = clean == sample.clean && (!sample.clean || shape);
    if (!ok)
      std::printf("  %s: clean %d, shape %d\n", sample.label,
                  static_cast<int>(clean), static_cast<int>(shape));
    CHECK(ok);
  }

  // Each missing closing quote takes the value's opener, even during recovery.
  const auto repaired = parser.parse(
      "leading:{ \"key \"\nvalue\" \"b\" \"2\" \"c\" \"3\" \"d \"\nend\" \"e\" "
      "\"5\" }\n",
      cursiv::kNoCancel);
  CHECK(repaired.accepted && repaired.diagnostics.size() == 2 &&
        repaired.diagnostics[0].kind == cursiv::DiagnosticKind::Replaced &&
        repaired.diagnostics[0].begin == 10 &&
        repaired.diagnostics[0].end == 14 &&
        repaired.diagnostics[1].kind == cursiv::DiagnosticKind::Replaced &&
        repaired.diagnostics[1].begin == 40 &&
        repaired.diagnostics[1].end == 42);
  const auto* doc = repaired.valueAs<tleading::ast::Document>();
  CHECK(doc && doc->entities.size() == 1);
  if (doc && doc->entities.size() == 1) {
    const auto& pairs = doc->entities.front()->keyvalues;
    CHECK(pairs.size() == 5 && pairs[0]->value == "\nvalue" &&
          pairs[1]->key == "b" && pairs[2]->value == "3" &&
          pairs[3]->value == "\nend" && pairs[4]->value == "5");
  }

  const struct {
    std::string_view text;
    cursiv::DiagnosticKind kind;
    std::size_t end;
    std::string_view expected;
  } quotes[] = {
      {"leading:{ \"a\" hello world\"\n \"b\" \"2\"\n \"c\" \"3\" }\n",
       cursiv::DiagnosticKind::Replaced, 26, ""},
      {"leading:{ \"a\" \"\"€\"\n \"b\" \"2\"\n \"c\" \"3\" }\n",
       cursiv::DiagnosticKind::Deleted, 15, "€"},
  };
  for (const auto& sample : quotes) {
    const auto r = parser.parse(sample.text, cursiv::kNoCancel);
    CHECK(r.accepted && r.diagnostics.size() == 1 &&
          r.diagnostics[0].kind == sample.kind &&
          r.diagnostics[0].begin == 14 && r.diagnostics[0].end == sample.end);
    const auto* map = r.valueAs<tleading::ast::Document>();
    CHECK(map && map->entities.size() == 1);
    if (!map || map->entities.size() != 1) continue;
    const auto& pairs = map->entities.front()->keyvalues;
    CHECK(pairs.size() == 3 && pairs[0]->key == "a" &&
          pairs[0]->value == sample.expected && pairs[1]->key == "b" &&
          pairs[1]->value == "2" && pairs[2]->key == "c" &&
          pairs[2]->value == "3");
  }
}

}  // namespace

void run() { read(*ttrivia::generated::Lr::createParser()); }

}  // namespace leading_cases

namespace lines_cases {

// A block's last entry reads no newline: the one in front of `end` is trivia
// to it, though a member on the next line reads it. The implied tags of this
// suite build its LR table with the lookaheads of each caller apart.

namespace {

void a_block_ends_before_its_newline(const cursiv::Parser& parser) {
  const struct {
    std::string_view text;
    std::size_t statements;
  } cases[] = {
      {"when\nb -> a\nelse -> a\nend", 1},
      {"when\nelse -> a = b\nend\nx", 2},
      {"when\nelse -> a\n.b\nend", 1},
  };
  for (const auto& sample : cases) {
    // The AST holds views into the text it was read from: keep it alive.
    const std::string source = "lines:" + std::string(sample.text);
    const cursiv::ParseResult r = parser.parse(source, cursiv::kNoCancel);
    const auto* const lines = r.valueAs<tunary::ast::Lines>();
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

}  // namespace

void run() {
  a_block_ends_before_its_newline(*ttrivia::generated::Lr::createParser());
}

}  // namespace lines_cases

int main() {
  cursiv::test::countExpectations();
  trivia_cases::run();
  implied_tag_cases::run();
  region_cases::run();
  leading_cases::run();
  lines_cases::run();
  return cursiv::test::report("Trivia_test");
}
