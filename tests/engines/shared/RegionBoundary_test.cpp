#include <algorithm>
#include <cstdio>
#include <ranges>
#include <string>
#include <string_view>
#include <vector>

#include "cursiv/grammar/NextFeature.hpp"
#include "cursiv/parser/Parser.hpp"
#include "cursiv/syntax-tree/ParseResult.hpp"
#include "cursiv/Check.hpp"
#include "cursiv/ParseHelper.hpp"
#include "engines/shared/Checks.hpp"
#include "engines/shared/RegionBoundaryGrammar.hpp"
#include "regionboundarylr/generated/Suite/Module.hpp"

namespace {
using tregionboundary::Document;
struct Reading {
  const cursiv::Parser& parser;
  const char* engine;

  cursiv::ParseResult parse(std::string_view source) const {
    return parser.parse(source);
  }
};

bool clean(const cursiv::ParseResult& result) {
  return result.accepted && !result.cst().recovered() &&
         result.diagnostics.empty();
}

void accepts(const Reading& parser, std::string_view source,
             std::size_t count, std::string_view expected = "x") {
  const auto result = parser.parse(source);
  const auto* doc = result.valueAs<Document>();
  if (!clean(result))
    std::fprintf(stderr, "region boundary [%s]: expected clean %.*s\n",
                 parser.engine, int(source.size()), source.data());
  CHECK(clean(result));
  CHECK(doc && !doc->parent && result.nodes().size() == 1);
  CHECK(doc && doc->items.size() == count);
  CHECK(result.cst().text() == source);
  if (doc)
    for (const auto item : doc->items) CHECK(item == expected);
}

void rejects(const Reading& parser, std::string_view source) {
  const auto result = parser.parse(source);
  if (clean(result))
    std::fprintf(stderr, "region boundary [%s]: unexpected clean %.*s\n",
                 parser.engine, int(source.size()), source.data());
  CHECK(!clean(result));
}

void required_tail_keeps_the_callers_boundary(const Reading& parser) {
  for (const std::string_view mode : {"required:", "some:", "called:"}) {
    for (const std::string_view text : {"[x].", "[x ].", "[x\n].",
                                        "[xx].", "[xx ].", "[xxx] .", " [xx ] . "}) {
      const auto count = text.find("xxx") != std::string_view::npos ? 3u
                       : text.find("xx") != std::string_view::npos ? 2u : 1u;
      accepts(parser, std::string(mode) + std::string(text), count);
    }
    // A permissive lookahead may skip a blank before reducing the run.
    // Re-entering its tight mode must re-read from the committed position.
    for (const std::string_view text : {"[].", "[ x].", "[x x].",
                                        "[xx x].", "[x\nx].", "[x ~x]."})
      rejects(parser, std::string(mode) + std::string(text));
  }
}

void the_written_closing_token_decides_trivia(const Reading& parser) {
  accepts(parser, "fixed:[xx].", 2);
  accepts(parser, "fixed: [xx ] . ", 2);
  for (const std::string_view source : {"fixed:[x].", "fixed:[xxx].",
                                        "fixed:[ x x].", "fixed:[x x]."})
    rejects(parser, source);
  accepts(parser, "inside:[].", 0);
  accepts(parser, "inside:[xxx] . ", 3);
  for (const std::string_view source : {"inside:[ ].", "inside:[x ].",
                                        "inside:[ x].", "inside:[x x]."})
    rejects(parser, source);
  accepts(parser, "same: [ ] . ", 0);
  accepts(parser, "same: [ ~ x ~ ] . ", 1);
}

void an_empty_tail_keeps_the_callers_boundary(const Reading& parser) {
  for (const std::string_view mode : {"optional:", "called-option:"}) {
    for (const std::string_view text : {"[].", "[ ].", "[\n].", "~[~]~."})
      accepts(parser, std::string(mode) + std::string(text), 0);
    for (const std::string_view text : {"[x].", "[x ].", "[x\n].", "~[x~]~."})
      accepts(parser, std::string(mode) + std::string(text), 1);
    for (const std::string_view text : {"[ x].", "[~x].", "[\nx].", "[xx]."})
      rejects(parser, std::string(mode) + std::string(text));
  }
}

void a_called_first_item_keeps_the_callers_gap(const Reading& parser) {
  for (const std::string_view source : {"called-entry: x].",
                                       "called-entry:\nx ].",
                                       "called-entry:~x~]~."})
    accepts(parser, source, 1);
  accepts(parser, "called-entry: ].", 0);
  for (const std::string_view source : {"called-entry:xx].",
                                       "called-entry:x x].",
                                       "called-entry:x~x].",
                                       "called-entry:x\nx]."})
    rejects(parser, source);
}

// A called rule's last token ends the region when the optional part after it
// is absent.
void a_called_last_token_keeps_the_callers_boundary(const Reading& parser) {
  for (const std::string_view mode :
       {"called-tail:", "called-many:", "called-unordered:",
        "called-nullable:"}) {
    for (const std::string_view text :
         {"[x].", "[x ].", "[x\n].", "~[x~]~.", "[x!].", "[x! ] ."})
      accepts(parser, std::string(mode) + std::string(text), 1);
    accepts(parser, std::string(mode) + "[xx ] .", 2);
    for (const std::string_view text : {"[x !].", "[x x].", "[ x].", "[x~!]."})
      rejects(parser, std::string(mode) + std::string(text));
  }
  accepts(parser, "called-unordered:[!x ].", 1);
  rejects(parser, "called-unordered:[! x].");
}

void a_larger_floor_keeps_the_same_boundaries(const Reading& parser) {
  for (const std::string_view source : {"two:[xx].", "two:[xx ].",
                                       "two:[xx\n].", "two:~[xx~]~."})
    accepts(parser, source, 2);
  accepts(parser, "two:[xxx ].", 3);
  for (const std::string_view source : {"two:[].", "two:[x].", "two:[ x x].",
                                       "two:[x x].", "two:[xx x]."})
    rejects(parser, source);
}

void hidden_trivia_is_kept_only_outside_the_region(const Reading& parser) {
  const std::string_view source = "required:~[xx~]~.";
  const auto result = parser.parse(source);
  CHECK(clean(result));
  const auto* doc = result.valueAs<Document>();
  CHECK(doc && doc->items.size() == 2 && result.nodes().size() == 1);
  CHECK(result.cst().text() == source);
  const auto notes = hidden_leaves(result);
  for (const cursiv::NodeId id : notes) CHECK(result.cst().text(id) == "~");
  CHECK(notes.size() == 3);
  for (const std::string_view text : {"required:[~x].", "required:[x~x]."})
    rejects(parser, text);
}

void a_long_run_keeps_the_same_boundaries(const Reading& parser) {
  for (const std::size_t count : {2048u, 4096u}) {
    const std::string text = "required:[" + std::string(count, 'x') + " ] .";
    accepts(parser, text, count);
    const std::string split = "required:[" + std::string(count, 'x') + " x].";
    rejects(parser, split);
  }
}

void distinct_tokens_may_share_a_prefix(const Reading& parser) {
  for (const std::string_view source : {"same-head:[ab.", "same-head:[ ab .",
                                       "same-head:az[azabaz."})
    accepts(parser, source, 0);
  for (const std::string_view source : {"same-head:[aaab.", "same-head:[aa ab .",
                                       "same-head:az[aaazabaz."})
    accepts(parser, source, 1, "aa");
  for (const std::string_view source : {"same-head:[ aaab.",
                                       "same-head:[azaaab.",
                                       "same-head:[aaaaab."})
    rejects(parser, source);
  accepts(parser, "pattern-head:[ab.", 0);
  accepts(parser, "pattern-head:[acac ab.", 2, "ac");
  accepts(parser, "pattern-head:[acccazab.", 1, "accc");
  rejects(parser, "pattern-head:[ac ac ab.");
  accepts(parser, "short-item:[ab.", 0);
  accepts(parser, "short-item:[aab.", 1, "a");
  accepts(parser, "short-item:[a ab.", 1, "a");
  rejects(parser, "short-item:[ aab.");
  accepts(parser, "long-item:[a.", 0);
  accepts(parser, "long-item:[aba.", 1, "ab");
  accepts(parser, "long-item:[ab a.", 1, "ab");
  rejects(parser, "long-item:[ aba.");
}

void a_nest_at_the_head_keeps_the_callers_gap(const Reading& parser) {
  for (const std::string_view source :
       {"nest-head:x.x;", "nest-head:x .x;", "nest-head:x\n.x ;",
        "nest-head:~x~.x~;", "nest-head:x :x;", "nest-head:x~:x;"}) {
    const auto result = parser.parse(source);
    if (!clean(result))
      std::fprintf(stderr, "region boundary [%s]: expected clean %.*s\n",
                   parser.engine, int(source.size()), source.data());
    CHECK(clean(result));
    const auto* doc = result.valueAs<Document>();
    CHECK(doc && doc->items.size() == 1 && doc->in && doc->in->parent == doc);
    CHECK(result.cst().text() == source);
  }
  for (const std::string_view source : {"nest-head:x. x;", "nest-head:x.~x;", "nest-head:x: x;"})
    rejects(parser, source);
}

void a_commit_at_the_tail_keeps_the_callers_gap(const Reading& parser) {
  for (const std::string_view source :
       {"commit-tail:;", "commit-tail: ;", "commit-tail:~;"})
    accepts(parser, source, 0);
  for (const std::string_view source :
       {"commit-tail:,x;", "commit-tail: ,x ;", "commit-tail:,x\n;",
        "commit-tail:~,x~;"})
    accepts(parser, source, 1);
  accepts(parser, "commit-tail:,x,x ;", 2);
  for (const std::string_view source :
       {"commit-tail:, x;", "commit-tail:,x ,x;", "commit-tail:,x~,x;"})
    rejects(parser, source);
  // A region that skips less than its caller, not only one that skips nothing.
  accepts(parser, "commit-note:[;", 0);
  accepts(parser, "commit-note:[ ,x ,x ~ ;", 2);
  accepts(parser, "commit-note:[,x~;", 1);
  rejects(parser, "commit-note:[~,x;");
  rejects(parser, "commit-note:[,x~,x;");
}

void leading_runs_keep_their_writes(const Reading& parser) {
  const auto check = [&](std::string_view source,
                         std::vector<std::string_view> want) {
    const auto result = parser.parse(source);
    CHECK(clean(result));
    const auto* doc = result.valueAs<Document>();
    CHECK(doc && doc->items == want);
    if (doc && doc->items != want) {
      std::fprintf(stderr, "region runs [%s] %.*s:", parser.engine,
                   int(source.size()), source.data());
      for (const auto item : doc->items)
        std::fprintf(stderr, " '%.*s'", int(item.size()), item.data());
      std::fprintf(stderr, "\n");
    }
  };
  check("runs:y,z!w.;", {"y,", "z!", "w."});
  check("runs: y,,z!!.;", {"y,,", "z!!", "."});
  check("runs:y,!w;", {"y,", "!", "w"});
}

std::vector<std::string> offered(const Reading& reading, std::string text) {
  const std::size_t caret = text.find("<|>");
  text.erase(caret, 3);
  const cursiv::ParseResult result = reading.parse(text);
  std::vector<cursiv::NextFeature> next;
  const auto at = static_cast<cursiv::TextOffset>(caret);
  reading.parser.nextFeaturesAt(result.cst(), at, at, next);
  std::vector<std::string> out;
  for (const cursiv::NextFeature& f : next) {
    const auto& grammar = reading.parser.getGrammar();
    const auto spellings = grammar.terminalSpellings(f.feature);
    if (spellings.empty()) out.emplace_back(grammar.terminalName(f.feature));
    for (const std::string_view s : spellings) out.emplace_back(s);
  }
  std::sort(out.begin(), out.end());
  out.erase(std::unique(out.begin(), out.end()), out.end());
  return out;
}

// A gap the region refuses is deleted in one edit, however long, with the text
// its fault drops: the items on both sides stay, the tree is whole, and a caret
// past them is offered what follows.
void a_refused_gap_is_deleted_alone(const Reading& parser) {
  const struct {
    std::string_view text;
    cursiv::TextOffset begin, end;
  } cases[] = {
      {"required:[x x].", 11, 12},     {"some:[x x].", 7, 8},
      {"called:[x x].", 9, 10},        {"required:[x~x].", 11, 12},
      {"commit-note:[,x~,x;", 15, 16}, {"some:[x ~ x].", 7, 10},
      {"called:[x \n~ x].", 9, 13},   {"nest:[(~)x].", 6, 9},
      {"fixed:[x ~ x].", 8, 11},       {"required:[ c x].", 10, 13},
      {"some:[x c x].", 7, 10},        {"called:[ ~ c x].", 8, 13},
      {"commit-note:[,x~~~~~~~~,x;", 15, 23}, {"called-many:[ !\nx].", 13, 16},
      {"commit-note:[,x~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ,x;", 15, 63},
  };
  for (const auto& sample : cases) {
    const auto result = parser.parse(sample.text);
    const auto* doc = result.valueAs<Document>();
    CHECK(result.accepted && result.diagnostics.size() == 1 &&
          result.diagnostics[0].kind == cursiv::DiagnosticKind::Deleted &&
          result.diagnostics[0].begin == sample.begin && result.diagnostics[0].end == sample.end);
    const auto items = std::ranges::count(sample.text.substr(sample.text.find(':')), 'x');
    CHECK(doc && doc->items.size() == static_cast<std::size_t>(items));
    cursiv::test::expectValidTree(parser.parser, sample.text);
  }
  // However many gaps the region refuses, each blank goes alone and the closers written stay.
  std::string many = "called-many:[x";
  for (int i = 0; i < 10000; ++i) many += " !";
  many += "].";
  for (const std::string_view text : {std::string_view("called-many:[x ! ! !]."),
                                      std::string_view("called-many:[x ! ! !]"),
                                      std::string_view(many)}) {
    const auto result = parser.parse(text);
    std::size_t gaps = 0, closing = 0;
    for (const cursiv::ParseDiagnostic& d : result.diagnostics) {
      gaps += d.kind == cursiv::DiagnosticKind::Deleted && d.end == d.begin + 1 &&
              text[d.begin] == ' ';
      closing += d.kind == cursiv::DiagnosticKind::Inserted && d.begin == text.size();
    }
    CHECK(result.accepted && gaps == static_cast<std::size_t>(std::ranges::count(text, '!')) &&
          gaps + closing == result.diagnostics.size());
  }
  // A comment only another region reads is no comment here: the item in it stays.
  // A comment the caller hides goes whole, though it opens on a token the region reads.
  for (const std::string_view text :
       {"some:[ ~~ x#x \n x].", "slash:[x//c\nx//c\nx//c\nx].", "slash:[x//c\n\r\nxxx//c\nx]."}) {
    const auto result = parser.parse(text);
    const auto* doc = result.valueAs<Document>();
    CHECK(result.accepted && doc &&
          doc->items.size() == static_cast<std::size_t>(std::ranges::count(text, 'x')));
    cursiv::test::expectValidTree(parser.parser, text);
  }
  // A blank between words goes alone: the words around it stay.
  for (const std::string_view text : {"word:[ab x].", "word:[x ab x].", "word:[ab ab]."}) {
    const auto result = parser.parse(text);
    const auto* doc = result.valueAs<Document>();
    CHECK(result.accepted && doc &&
          doc->items.size() == static_cast<std::size_t>(std::ranges::count(text, 'x')) &&
          std::ranges::all_of(result.diagnostics, [&](const cursiv::ParseDiagnostic& d) {
            return d.kind == cursiv::DiagnosticKind::Deleted && d.end == d.begin + 1 &&
                   text[d.begin] == ' ';
          }));
  }
  // A quote left open ends at its line end: its closer is written there and no line end goes.
  {
    const std::string_view text = "quote:'x\n x\n x'.";
    const auto result = parser.parse(text);
    CHECK(result.accepted && !result.diagnostics.empty() &&
          result.diagnostics[0].kind == cursiv::DiagnosticKind::Inserted &&
          result.diagnostics[0].begin == 8 &&
          std::ranges::none_of(result.diagnostics, [&](const cursiv::ParseDiagnostic& d) {
            return text.substr(d.begin, d.end - d.begin).find('\n') != std::string_view::npos;
          }));
  }
  CHECK(offered(parser, "called-many:[x ! ! !]<|>") == std::vector<std::string>{"."});
  CHECK(offered(parser, "some:[x ~ x]<|>") == std::vector<std::string>{"."});
}

// Each candidate crosses the whole gap in front of it under its own alphabet,
// the comments in it included: a region's token does not cross its caller's
// comment, and the caller's closer does.
void a_caret_crosses_the_gap_under_each_candidates_alphabet(
    const Reading& reading) {
  const auto check = [&](const std::string& text,
                         const std::vector<std::string>& want) {
    const auto got = offered(reading, text);
    CHECK(got == want);
    if (got != want) {
      std::fprintf(stderr, "region caret [%s] %s:", reading.engine,
                   text.c_str());
      for (const std::string& s : got) std::fprintf(stderr, " %s", s.c_str());
      std::fprintf(stderr, "\n");
    }
  };
  check("many:~xx~<|>].", {"]"});
  check("many:~xx<|>~].", {"]", "x"});
  check("many:xx ~ <|>].", {"]"});
  check("commit-note:[ ,x ,x ~ <|>;", {";"});
  check("commit-note:[ ,x ,x ~ ~\n~ <|>;", {";"});
  check("commit-note:[ ,x ,x ~<|>;", {";"});
  check("commit-note:[ ,x ,x <|>~;", {",", ";"});
  check("commit-note:[,x~<|>;", {";"});
  check("commit-tail:,x~<|>;", {";"});
  check("commit-tail:,x <|>;", {";"});
  // A condition asked of the first `~` skips the rest of them: the candidate
  // changes what it answers, however far from it the caret stands.
  accepts(reading, "skip-has:~~x.", 1);
  rejects(reading, "skip-not:~~x.");
  check("skip-has:~~<|>y.", {"x", "y", "~"});
  check("skip-has:~~~~~~~~~~~~~~~~<|>y.", {"x", "y", "~"});
  check("skip-not:~~<|>", {".", "~"});
  check("skip-not:~~<|>.", {".", "~"});
  check("skip-not:~~~~~~~~~~~~~~~~<|>.", {".", "~"});
  check("skip-not:<|>~~~~~~~~~~~~~~~~x.", {"."});
  check("skip-not:<|>" + std::string(600, '~') + "x.", {"."});
  accepts(reading, "skip-nested:~~x.", 1);
  rejects(reading, "skip-nested:~~y.");
  check("skip-nested:~~<|>.", {"x"});
  check("skip-rec:a~<|>", {".", "~"});
  check("skip-rec:a~~~~~~~~<|>", {".", "~"});
  check("skip-rec:a~~~~~~~~<|>.", {".", "~"});
  // Each reading asks its conditions of the token its own trivia make.
  accepts(reading, "lines:x<\n ?", 0);
  check("lines:x<<|>\n ?", {"LINES"});
  check("lines:x<<|>" + std::string(600, '\n') + " ?", {"LINES"});
}

}  // namespace

int main() {
  const auto lr = tregionboundary::generated::Suite::createParser();
  for (const Reading parser : {Reading{*lr, "LR"}}) {
    accepts(parser, "gap-cache:pa b", 1, "b");
    accepts(parser, "gap-cache:pa  b", 0);
    rejects(parser, "gap-cache:pab");
    accepts(parser, "host:foo$", 0);
    rejects(parser, "host:foo_");
    accepts(parser, "section:[foo_]", 0);
    rejects(parser, "section:[foo$]");
    const auto typo = parser.parse("section:[fo o_]");
    CHECK(typo.accepted && typo.diagnostics.size() == 1 &&
          typo.diagnostics[0].kind == cursiv::DiagnosticKind::Replaced &&
          typo.diagnostics[0].begin == 9 && typo.diagnostics[0].end == 13);
    required_tail_keeps_the_callers_boundary(parser);
    a_refused_gap_is_deleted_alone(parser);
    the_written_closing_token_decides_trivia(parser);
    an_empty_tail_keeps_the_callers_boundary(parser);
    a_called_first_item_keeps_the_callers_gap(parser);
    a_called_last_token_keeps_the_callers_boundary(parser);
    a_larger_floor_keeps_the_same_boundaries(parser);
    hidden_trivia_is_kept_only_outside_the_region(parser);
    a_long_run_keeps_the_same_boundaries(parser);
    distinct_tokens_may_share_a_prefix(parser);
    a_nest_at_the_head_keeps_the_callers_gap(parser);
    a_commit_at_the_tail_keeps_the_callers_gap(parser);
    leading_runs_keep_their_writes(parser);
    a_caret_crosses_the_gap_under_each_candidates_alphabet(parser);
  }
  return cursiv::test::report("RegionBoundary_test");
}
