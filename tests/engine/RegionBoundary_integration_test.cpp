#include <algorithm>
#include <cstdio>
#include <ranges>
#include <string>
#include <string_view>
#include <vector>

#include "cursiv/Check.hpp"
#include "cursiv/ParseHelper.hpp"
#include "cursiv/parser/Parser.hpp"
#include "cursiv/syntax-tree/ParseResult.hpp"
#include "engine/RegionBoundaryGrammar.hpp"
#include "regionboundarylr/generated/Suite/Module.hpp"
#include "support/CaretOffers.hpp"
#include "support/Checks.hpp"

namespace {
using caret_offers::check_offers;
using tregionboundary::Document;

void accepts(const cursiv::Parser& parser, std::string_view source,
             std::size_t count, std::string_view expected = "x") {
  const auto result = read_clean(parser, source);
  const auto* doc = result.valueAs<Document>();
  CHECK(doc && !doc->parent && result.nodes().size() == 1);
  CHECK(doc && doc->items == std::vector<std::string_view>(count, expected));
  CHECK(result.cst().text() == source);
}

void required_tail_keeps_the_callers_boundary(const cursiv::Parser& parser) {
  for (const std::string_view mode : {"required:", "some:", "called:"}) {
    for (const std::string_view text : {"[x].", "[x ].", "[x\n].", "[xx].",
                                        "[xx ].", "[xxx] .", " [xx ] . "}) {
      const auto count = text.find("xxx") != std::string_view::npos  ? 3u
                         : text.find("xx") != std::string_view::npos ? 2u
                                                                     : 1u;
      accepts(parser, std::string(mode) + std::string(text), count);
    }
    // A permissive lookahead may skip a blank before reducing the run.
    // Re-entering its tight mode must re-read from the committed position.
    for (const std::string_view text :
         {"[].", "[ x].", "[x x].", "[xx x].", "[x\nx].", "[x ~x]."})
      rejects(parser, std::string(mode) + std::string(text));
  }
}

void a_condition_that_begins_a_region_reads_its_token(
    const cursiv::Parser& parser) {
  for (const std::string gap : {"", " ", "~", " ~ \n"}) {
    accepts(parser, "marked:" + gap + "ab!" + gap + "ab!.", 2, "ab");
    accepts(parser, "unmarked:" + gap + "cd!" + gap + "- cd.", 2, "cd");
    rejects(parser, "marked:" + gap + "cd!.");
    rejects(parser, "unmarked:" + gap + "ab!.");
    rejects(parser, "unmarked:- cd" + gap + " ab!.");
  }
}

void the_written_closing_token_decides_trivia(const cursiv::Parser& parser) {
  accepts(parser, "fixed:[xx].", 2);
  accepts(parser, "fixed: [xx ] . ", 2);
  for (const std::string_view source :
       {"fixed:[x].", "fixed:[xxx].", "fixed:[ x x].", "fixed:[x x]."})
    rejects(parser, source);
  accepts(parser, "inside:[].", 0);
  accepts(parser, "inside:[xxx] . ", 3);
  for (const std::string_view source :
       {"inside:[ ].", "inside:[x ].", "inside:[ x].", "inside:[x x]."})
    rejects(parser, source);
  accepts(parser, "same: [ ] . ", 0);
  accepts(parser, "same: [ ~ x ~ ] . ", 1);
}

void an_empty_tail_keeps_the_callers_boundary(const cursiv::Parser& parser) {
  for (const std::string_view mode : {"optional:", "called-option:"}) {
    for (const std::string_view text : {"[].", "[ ].", "[\n].", "~[~]~."})
      accepts(parser, std::string(mode) + std::string(text), 0);
    for (const std::string_view text : {"[x].", "[x ].", "[x\n].", "~[x~]~."})
      accepts(parser, std::string(mode) + std::string(text), 1);
    for (const std::string_view text : {"[ x].", "[~x].", "[\nx].", "[xx]."})
      rejects(parser, std::string(mode) + std::string(text));
  }
}

void a_called_first_item_keeps_the_callers_gap(const cursiv::Parser& parser) {
  for (const std::string_view source :
       {"called-entry: x].", "called-entry:\nx ].", "called-entry:~x~]~."})
    accepts(parser, source, 1);
  accepts(parser, "called-entry: ].", 0);
  for (const std::string_view source :
       {"called-entry:xx].", "called-entry:x x].", "called-entry:x~x].",
        "called-entry:x\nx]."})
    rejects(parser, source);
}

// A called rule's last token ends the region when the optional part after it
// is absent.
void a_called_last_token_keeps_the_callers_boundary(
    const cursiv::Parser& parser) {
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

void a_larger_floor_keeps_the_same_boundaries(const cursiv::Parser& parser) {
  for (const std::string_view source :
       {"two:[xx].", "two:[xx ].", "two:[xx\n].", "two:~[xx~]~."})
    accepts(parser, source, 2);
  accepts(parser, "two:[xxx ].", 3);
  for (const std::string_view source :
       {"two:[].", "two:[x].", "two:[ x x].", "two:[x x].", "two:[xx x]."})
    rejects(parser, source);
}

void hidden_trivia_is_kept_only_outside_the_region(
    const cursiv::Parser& parser) {
  const std::string_view source = "required:~[xx~]~.";
  const auto result = read_clean(parser, source);
  const auto* doc = result.valueAs<Document>();
  CHECK(doc && doc->items.size() == 2 && result.nodes().size() == 1);
  CHECK(result.cst().text() == source);
  const auto notes = hidden_leaves(result);
  for (const cursiv::NodeId id : notes) CHECK(result.cst().text(id) == "~");
  CHECK(notes.size() == 3);
  for (const std::string_view text : {"required:[~x].", "required:[x~x]."})
    rejects(parser, text);
}

void a_token_hidden_in_a_region_is_kept_there(const cursiv::Parser& parser) {
  const auto result = read_clean(parser, "bar:[x|x]|");
  const auto bars = hidden_leaves(result);
  CHECK(bars.size() == 1);
  for (const cursiv::NodeId id : bars) CHECK(result.cst().text(id) == "|");
}

void a_long_run_keeps_the_same_boundaries(const cursiv::Parser& parser) {
  for (const std::size_t count : {2048u, 4096u}) {
    const std::string text = "required:[" + std::string(count, 'x') + " ] .";
    accepts(parser, text, count);
    const std::string split = "required:[" + std::string(count, 'x') + " x].";
    rejects(parser, split);
  }
}

void distinct_tokens_may_share_a_prefix(const cursiv::Parser& parser) {
  for (const std::string_view source :
       {"same-head:[ab.", "same-head:[ ab .", "same-head:az[azabaz."})
    accepts(parser, source, 0);
  for (const std::string_view source :
       {"same-head:[aaab.", "same-head:[aa ab .", "same-head:az[aaazabaz."})
    accepts(parser, source, 1, "aa");
  for (const std::string_view source :
       {"same-head:[ aaab.", "same-head:[azaaab.", "same-head:[aaaaab."})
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

void a_nest_at_the_head_keeps_the_callers_gap(const cursiv::Parser& parser) {
  for (const std::string_view source :
       {"nest-head:x.x;", "nest-head:x .x;", "nest-head:x\n.x ;",
        "nest-head:~x~.x~;", "nest-head:x :x;", "nest-head:x~:x;"}) {
    const auto result = read_clean(parser, source);
    const auto* doc = result.valueAs<Document>();
    CHECK(doc && doc->items.size() == 1 && doc->in && doc->in->parent == doc);
    CHECK(result.cst().text() == source);
  }
  for (const std::string_view source :
       {"nest-head:x. x;", "nest-head:x.~x;", "nest-head:x: x;"})
    rejects(parser, source);
}

// The first alternative of the node is preferred, whatever region it opens.
void a_node_at_the_head_keeps_its_choice(const cursiv::Parser& parser) {
  for (const std::string prefix :
       {"lead:", "tight-lead:", "run-lead:", "tight-run-lead:", "tested-lead:",
        "tight-tested-lead:"}) {
    const bool runs = prefix.ends_with("run-lead:");
    const auto items = [&](std::string_view text) {
      const auto result = read_clean(parser, prefix + std::string(text));
      const auto* doc = result.valueAs<Document>();
      CHECK(doc && doc->in);
      return doc && doc->in
                 ? std::pair(doc->in->items.size(), doc->items.size())
                 : std::pair<std::size_t, std::size_t>();
    };
    CHECK(items(";") == std::pair(std::size_t{0}, std::size_t{0}));
    CHECK(items("x;") == std::pair(std::size_t{0}, std::size_t{1}));
    CHECK(items("xx;") == (runs ? std::pair(std::size_t{2}, std::size_t{0})
                                : std::pair(std::size_t{1}, std::size_t{1})));
    CHECK(items("x=;") == std::pair(std::size_t{1}, std::size_t{0}));
    rejects(parser, prefix + "\"%;");
  }
}

void a_commit_at_the_tail_keeps_the_callers_gap(const cursiv::Parser& parser) {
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

void leading_runs_keep_their_writes(const cursiv::Parser& parser) {
  const auto check = [&](std::string_view source,
                         std::vector<std::string_view> want) {
    const auto result = read_clean(parser, source);
    const auto* doc = result.valueAs<Document>();
    CHECK(doc && doc->items == want);
    if (doc && doc->items != want) {
      std::fprintf(stderr, "region runs %.*s:", int(source.size()),
                   source.data());
      for (const auto item : doc->items)
        std::fprintf(stderr, " '%.*s'", int(item.size()), item.data());
      std::fprintf(stderr, "\n");
    }
  };
  check("runs:y,z!w.;", {"y,", "z!", "w."});
  check("runs: y,,z!!.;", {"y,,", "z!!", "."});
  check("runs:y,!w;", {"y,", "!", "w"});
}

// The items written behind the text's prefix.
std::size_t written_items(std::string_view text) {
  return static_cast<std::size_t>(
      std::ranges::count(text.substr(text.find(':')), 'x'));
}

// Whether the repair dropped one blank of the text.
bool drops_a_blank(const cursiv::ParseDiagnostic& d, std::string_view text) {
  return d.kind == cursiv::DiagnosticKind::Deleted && d.end == d.begin + 1 &&
         text[d.begin] == ' ';
}

// A gap the region refuses is deleted in one edit, however long, with the text
// its fault drops: the items on both sides stay, the tree is whole, and a caret
// past them is offered what follows.
void a_refused_gap_is_deleted_alone(const cursiv::Parser& parser) {
  const struct {
    std::string_view text;
    cursiv::TextOffset begin, end;
  } cases[] = {
      {"required:[x x].", 11, 12},
      {"some:[x x].", 7, 8},
      {"called:[x x].", 9, 10},
      {"required:[x~x].", 11, 12},
      {"commit-note:[,x~,x;", 15, 16},
      {"some:[x ~ x].", 7, 10},
      {"called:[x \n~ x].", 9, 13},
      {"nest:[(~)x].", 6, 9},
      {"fixed:[x ~ x].", 8, 11},
      {"required:[ c x].", 10, 13},
      {"some:[x c x].", 7, 10},
      {"called:[ ~ c x].", 8, 13},
      {"commit-note:[,x~~~~~~~~,x;", 15, 23},
      {"called-many:[ !\nx].", 13, 16},
      {"commit-note:[,x~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ,x;", 15,
       63},
  };
  for (const auto& sample : cases) {
    const auto result = parser.parse(sample.text, cursiv::kNoCancel);
    const auto* doc = result.valueAs<Document>();
    CHECK(result.accepted && result.diagnostics.size() == 1 &&
          result.diagnostics[0].kind == cursiv::DiagnosticKind::Deleted &&
          result.diagnostics[0].begin == sample.begin &&
          result.diagnostics[0].end == sample.end);
    CHECK(doc && doc->items.size() == written_items(sample.text));
    cursiv::test::expectValidTree(parser, sample.text);
  }
  check_offers(parser, "some:[x ~ x]<|>", {"."});
}

void each_refused_blank_goes_alone_and_the_closers_stay(
    const cursiv::Parser& parser) {
  std::string many = "called-many:[x";
  for (int i = 0; i < 1000; ++i) many += " !";
  many += "].";
  for (const std::string_view text :
       {std::string_view("called-many:[x ! ! !]."),
        std::string_view("called-many:[x ! ! !]"), std::string_view(many)}) {
    const auto result = parser.parse(text, cursiv::kNoCancel);
    std::size_t gaps = 0, closing = 0;
    for (const cursiv::ParseDiagnostic& d : result.diagnostics) {
      gaps += drops_a_blank(d, text);
      closing +=
          d.kind == cursiv::DiagnosticKind::Inserted && d.begin == text.size();
    }
    CHECK(result.accepted &&
          gaps == static_cast<std::size_t>(std::ranges::count(text, '!')) &&
          gaps + closing == result.diagnostics.size());
  }
  check_offers(parser, "called-many:[x ! ! !]<|>", {"."});
}

// Past the work a parse may spend on repairs, the text is marked as such and
// each fault is still reported.
void a_spent_budget_still_reports_each_fault(const cursiv::Parser& parser) {
  std::string text = "called-many:[x";
  for (int i = 0; i < 10000; ++i) text += " !";
  text += "].";
  const auto result = parser.parse(text, cursiv::kNoCancel);
  const auto count = [&](cursiv::DiagnosticKind kind) {
    return std::ranges::count(result.diagnostics, kind,
                              &cursiv::ParseDiagnostic::kind);
  };
  CHECK(result.accepted && count(cursiv::DiagnosticKind::Bounded) > 0 &&
        count(cursiv::DiagnosticKind::Deleted) == 10000);
}

// A comment only another region reads is no comment here: the item in it
// stays. A comment the caller hides goes whole, though it opens on a token the
// region reads.
void a_refused_comment_goes_whole_where_the_caller_hides_it(
    const cursiv::Parser& parser) {
  for (const std::string_view text :
       {"some:[ ~~ x#x \n x].", "slash:[x//c\nx//c\nx//c\nx].",
        "slash:[x//c\n\r\nxxx//c\nx]."}) {
    const auto result = parser.parse(text, cursiv::kNoCancel);
    const auto* doc = result.valueAs<Document>();
    CHECK(result.accepted && doc && doc->items.size() == written_items(text));
    cursiv::test::expectValidTree(parser, text);
  }
}

void a_refused_blank_leaves_the_words_around_it(const cursiv::Parser& parser) {
  for (const std::string_view text :
       {"word:[ab x].", "word:[x ab x].", "word:[ab ab]."}) {
    const auto result = parser.parse(text, cursiv::kNoCancel);
    const auto* doc = result.valueAs<Document>();
    CHECK(result.accepted && doc && doc->items.size() == written_items(text));
    for (const auto& d : result.diagnostics) CHECK(drops_a_blank(d, text));
  }
}

// A quote left open ends at its line end: its closer is written there and no
// line end goes.
void an_open_quote_is_closed_at_its_line_end(const cursiv::Parser& parser) {
  for (const std::string_view text :
       {"quote:'x\n x\n x.", "quote:'x\nx\nx\nx'."}) {
    const auto result = parser.parse(text, cursiv::kNoCancel);
    CHECK(result.accepted && !result.diagnostics.empty() &&
          result.diagnostics[0].kind == cursiv::DiagnosticKind::Inserted &&
          result.diagnostics[0].begin == 8);
    for (const auto& d : result.diagnostics)
      CHECK(text.substr(d.begin, d.end - d.begin).find('\n') == text.npos);
  }
}

// Each fault is repaired where it stands, however many there are: no quote is
// invented to swallow the lines between them.
void each_fault_is_repaired_on_its_own(const cursiv::Parser& parser) {
  for (std::size_t faults = 1; faults <= 6; ++faults) {
    std::string text = "calls:";
    std::vector<cursiv::TextOffset> missing;
    for (std::size_t i = 0; i < 12; ++i) {
      text += "\nf(x, y";
      if (i % 2 == 0 && i / 2 < faults)
        missing.push_back(static_cast<cursiv::TextOffset>(text.size()));
      else
        text += ')';
      text += ';';
    }
    const auto result = parser.parse(text, cursiv::kNoCancel);
    const auto* doc = result.valueAs<Document>();
    CHECK(result.accepted && doc && doc->items.size() == 12);
    CHECK(std::ranges::equal(
        result.diagnostics, missing, {}, [](const cursiv::ParseDiagnostic& d) {
          return d.kind == cursiv::DiagnosticKind::Inserted ? d.begin : 0;
        }));
    // Only what was written could have stood there.
    for (const auto& d : result.diagnostics) CHECK(d.also.empty());
  }
}

// A closer too many goes alone, with what follows still read.
void a_closer_too_many_is_deleted_alone(const cursiv::Parser& parser) {
  for (const std::string_view text :
       {"names:{a, b}, c, d}", "names-end:{a, b}, c, d}",
        "names-tail:{a, b}, c, d}", "names-end:{a, b}};",
        "groups:a; { b; }} c; { d; }"}) {
    const auto result = parser.parse(text, cursiv::kNoCancel);
    CHECK(result.accepted && result.diagnostics.size() == 1 &&
          result.diagnostics[0].kind == cursiv::DiagnosticKind::Deleted &&
          text.substr(
              result.diagnostics[0].begin,
              result.diagnostics[0].end - result.diagnostics[0].begin) == "}");
  }
}

// Terminals tie in the text, then others at each fault, where the repair first
// stops reading.
void a_repair_keeps_no_tie_of_a_read_it_drops(const cursiv::Parser& parser) {
  constexpr std::string_view closers = "<=>?@[]^_`";
  std::string text = "until:#| ";
  for (unsigned closed = 0; closed < 1u << closers.size(); ++closed) {
    text += R"(\")";
    for (std::size_t i = 0; i < closers.size(); ++i)
      if ((closed >> i & 1) != 0) text += closers[i];
    text += std::string(32, '|').append(closers) + " ab ";
  }
  const auto read = parser.parse(text, cursiv::kNoCancel);
  CHECK(read.value != nullptr && read.diagnostics.size() >= 1024);
}

// Each candidate crosses the whole gap in front of it under its own alphabet,
// the comments in it included: a region's token does not cross its caller's
// comment, and the caller's closer does.
void a_caret_crosses_the_gap_under_each_candidates_alphabet(
    const cursiv::Parser& parser) {
  check_offers(parser, "many:~xx~<|>].", {"]"});
  check_offers(parser, "many:~xx<|>~].", {"]", "x"});
  check_offers(parser, "many:xx ~ <|>].", {"]"});
  check_offers(parser, "commit-note:[ ,x ,x ~ <|>;", {";"});
  check_offers(parser, "commit-note:[ ,x ,x ~ ~\n~ <|>;", {";"});
  check_offers(parser, "commit-note:[ ,x ,x ~<|>;", {";"});
  check_offers(parser, "commit-note:[ ,x ,x <|>~;", {",", ";"});
  check_offers(parser, "commit-note:[,x~<|>;", {";"});
  check_offers(parser, "commit-tail:,x~<|>;", {";"});
  check_offers(parser, "commit-tail:,x <|>;", {";"});
  // A condition asked of the first `~` skips the rest of them: the candidate
  // changes what it answers, however far from it the caret stands.
  accepts(parser, "skip-has:~~x.", 1);
  rejects(parser, "skip-not:~~x.");
  check_offers(parser, "skip-has:~~<|>y.", {"x", "y", "~"});
  check_offers(parser, "skip-has:~~~~~~~~~~~~~~~~<|>y.", {"x", "y", "~"});
  check_offers(parser, "skip-not:~~<|>", {".", "~"});
  check_offers(parser, "skip-not:~~<|>.", {".", "~"});
  check_offers(parser, "skip-not:~~~~~~~~~~~~~~~~<|>.", {".", "~"});
  check_offers(parser, "skip-not:<|>~~~~~~~~~~~~~~~~x.", {"."});
  check_offers(parser, "skip-not:<|>" + std::string(600, '~') + "x.", {"."});
  accepts(parser, "skip-nested:~~x.", 1);
  rejects(parser, "skip-nested:~~y.");
  check_offers(parser, "skip-nested:~~<|>.", {"x"});
  check_offers(parser, "skip-rec:a~<|>", {".", "~"});
  check_offers(parser, "skip-rec:a~~~~~~~~<|>", {".", "~"});
  check_offers(parser, "skip-rec:a~~~~~~~~<|>.", {".", "~"});
  // Each reading asks its conditions of the token its own trivia make.
  accepts(parser, "lines:x<\n ?", 0);
  check_offers(parser, "lines:x<<|>\n ?", {"LINES"});
  check_offers(parser, "lines:x<<|>" + std::string(600, '\n') + " ?",
               {"LINES"});
}

// `count` items in a block of its own, and each note of the caller kept.
void consumes(const cursiv::Parser& parser, std::string_view source,
              std::size_t count) {
  static const auto reflection =
      tregionboundary::generated::Suite::createAstReflection();
  const auto result = read_clean(parser, source);
  const auto* doc = result.valueAs<tregionconsumption::Document>();
  CHECK(doc && doc->block && result.nodes().size() == 2);
  CHECK(result.cst().text() == source);
  if (!doc || !doc->block) return;
  check_tree(*reflection, result.cst(), *doc, nullptr);
  CHECK(doc->block->items == std::vector<std::string_view>(count, "x"));

  // Every note is the caller's, kept once, even after an empty block.
  std::vector<cursiv::TextOffset> expected;
  for (std::size_t at = 0; at < source.size(); ++at)
    if (source[at] == '~')
      expected.push_back(static_cast<cursiv::TextOffset>(at));
  std::vector<cursiv::TextOffset> actual;
  for (const cursiv::NodeId id : hidden_leaves(result)) {
    const auto& node = result.cst()[id];
    CHECK(result.cst().text(id) == "~");
    CHECK(node.end == node.begin + 1);
    actual.push_back(node.begin);
  }
  CHECK(actual == expected);
}

void owning_a_record_preserves_the_consuming_gap(const cursiv::Parser& parser) {
  for (const std::string_view source :
       {"owned:[].", "owned:[ ].", "owned:[\n].", "owned:~[~]~."})
    consumes(parser, source, 0);
  for (const std::string_view source :
       {"owned:[x].", "owned:[x ].", "owned:[x\n].", "owned:~[x~]~."})
    consumes(parser, source, 1);
  for (const std::string_view source :
       {"owned:[ x].", "owned:[~x].", "owned:[\nx].", "owned:[xx].",
        "owned:[x x]."})
    rejects(parser, source);

  consumes(parser, "block-some:[x].", 1);
  consumes(parser, "block-some: [xx ] .", 2);
  consumes(parser, "block-some:~[xxx~]~.", 3);
  for (const std::string_view source :
       {"block-some:[].", "block-some:[ ].", "block-some:[ x].",
        "block-some:[x x].", "block-some:[x~x].", "block-some:[x\nx]."})
    rejects(parser, source);
}

void the_first_item_keeps_the_callers_gap(const cursiv::Parser& parser) {
  consumes(parser, "entry: x].", 1);
  consumes(parser, "entry:\nxx ].", 2);
  consumes(parser, "entry:~xxx~]~.", 3);
  for (const std::string_view source :
       {"entry:].", "entry: ].", "entry:x x].", "entry:x~x].", "entry:x\nx]."})
    rejects(parser, source);

  consumes(parser, "maybe:].", 0);
  consumes(parser, "maybe: ].", 0);
  consumes(parser, "maybe:\nx].", 1);
  consumes(parser, "maybe:~x~]~.", 1);
  for (const std::string_view source : {"maybe:xx].", "maybe:x x]."})
    rejects(parser, source);

  consumes(parser, "many:].", 0);
  consumes(parser, "many: ].", 0);
  consumes(parser, "many: x].", 1);
  consumes(parser, "many:~xx~]~.", 2);
  for (const std::string_view source :
       {"many:x x].", "many:x~x].", "many:x\nx]."})
    rejects(parser, source);
}

void completion_respects_the_committed_gap(const cursiv::Parser& parser) {
  check_offers(parser, "owned:[<|> ].", {"]", "x"});
  check_offers(parser, "owned:[ <|>].", {"]"});
  check_offers(parser, "owned:[x <|>].", {"]"});
}

// Each arm tests the gap its own trivia make.
void a_gap_condition_is_asked_in_each_arm(const cursiv::Parser& parser) {
  accepts(parser, "gap-cache:pa b", 1, "b");
  accepts(parser, "gap-cache:pa  b", 0);
  rejects(parser, "gap-cache:pab");
}

// The longer sign needs a gap before it: where it has none, the short one is
// read, whatever another rule tests on the same sign.
void a_sign_refused_by_its_gap_is_read_again(const cursiv::Parser& parser) {
  for (const std::string_view text : {"++- +-.", "+- +-.", "++ +-.", "- +-."})
    accepts(parser, "signs:" + std::string(text), 0);
  rejects(parser, "signs:+++-.");
  accepts(parser, "touching:++.", 0);
  rejects(parser, "touching:+ +.");
}

// Past a blank the region's keyword cannot come: its text is read as a name.
void a_word_refused_by_its_region_is_read_again(const cursiv::Parser& parser) {
  for (const std::string before : {"touched:.", "touched:#"}) {
    accepts(parser, before + "ab ;", 0);
    accepts(parser, before + "abc;", 1, "abc");
    for (const std::string_view gap : {" ", "\n", "~", " ~ "})
      accepts(parser, before + std::string(gap) + "ab ;", 1, "ab");
  }
  accepts(parser, "touched:-# ;", 0);
}

void a_run_takes_all_it_can(const cursiv::Parser& parser) {
  for (const std::string prefix : {"most:", "most-then:", "then-most:"}) {
    const std::string text = prefix + "x/x xx.";
    const auto result = read_clean(parser, text);
    const auto* doc = result.valueAs<Document>();
    CHECK(doc && doc->items == std::vector<std::string_view>{"x/x", "xx"});
  }
}

// The first token left out stands past the notes that open the text, where the
// next one touches it.
void a_token_left_out_first_stands_past_the_notes(
    const cursiv::Parser& parser) {
  accepts(parser, "~^%%", 0);
  for (const std::string_view text : {"%%", "~%%", "~ ~%%"}) {
    const auto r = parser.parse(text, cursiv::kNoCancel);
    CHECK(r.accepted && r.diagnostics.size() == 1 &&
          r.diagnostics[0].kind == cursiv::DiagnosticKind::Inserted &&
          r.diagnostics[0].begin == text.size() - 2);
  }
}

void a_keyword_ends_at_a_word_boundary(const cursiv::Parser& parser) {
  accepts(parser, "host:foo$", 0);
  rejects(parser, "host:foo_");
}

}  // namespace

int main() {
  cursiv::test::countExpectations();
  const auto parser = tregionboundary::generated::Suite::createParser();
  a_gap_condition_is_asked_in_each_arm(*parser);
  a_sign_refused_by_its_gap_is_read_again(*parser);
  a_word_refused_by_its_region_is_read_again(*parser);
  a_run_takes_all_it_can(*parser);
  a_keyword_ends_at_a_word_boundary(*parser);
  a_token_left_out_first_stands_past_the_notes(*parser);
  required_tail_keeps_the_callers_boundary(*parser);
  a_refused_gap_is_deleted_alone(*parser);
  each_refused_blank_goes_alone_and_the_closers_stay(*parser);
  a_spent_budget_still_reports_each_fault(*parser);
  a_refused_comment_goes_whole_where_the_caller_hides_it(*parser);
  a_refused_blank_leaves_the_words_around_it(*parser);
  an_open_quote_is_closed_at_its_line_end(*parser);
  each_fault_is_repaired_on_its_own(*parser);
  a_closer_too_many_is_deleted_alone(*parser);
  a_repair_keeps_no_tie_of_a_read_it_drops(*parser);
  a_condition_that_begins_a_region_reads_its_token(*parser);
  the_written_closing_token_decides_trivia(*parser);
  an_empty_tail_keeps_the_callers_boundary(*parser);
  a_called_first_item_keeps_the_callers_gap(*parser);
  a_called_last_token_keeps_the_callers_boundary(*parser);
  a_larger_floor_keeps_the_same_boundaries(*parser);
  hidden_trivia_is_kept_only_outside_the_region(*parser);
  a_token_hidden_in_a_region_is_kept_there(*parser);
  a_long_run_keeps_the_same_boundaries(*parser);
  distinct_tokens_may_share_a_prefix(*parser);
  a_nest_at_the_head_keeps_the_callers_gap(*parser);
  a_node_at_the_head_keeps_its_choice(*parser);
  a_commit_at_the_tail_keeps_the_callers_gap(*parser);
  leading_runs_keep_their_writes(*parser);
  a_caret_crosses_the_gap_under_each_candidates_alphabet(*parser);
  owning_a_record_preserves_the_consuming_gap(*parser);
  the_first_item_keeps_the_callers_gap(*parser);
  completion_respects_the_committed_gap(*parser);
  return cursiv::test::report("RegionBoundary_integration_test");
}
