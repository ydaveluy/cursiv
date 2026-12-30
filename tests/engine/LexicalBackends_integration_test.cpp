#include <algorithm>
#include <bit>
#include <cstdint>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "cursiv/Check.hpp"
#include "cursiv/ExpectedBase.hpp"
#include "cursiv/ReplacedIndices.hpp"
#include "cursiv/engine/parser/Machine.hpp"
#include "cursiv/engine/parser/Split.hpp"
#include "cursiv/grammar/NextFeature.hpp"
#include "cursiv/parser/Parser.hpp"
#include "cursiv/syntax-tree/CstBuilder.hpp"
#include "cursiv/syntax-tree/ParseResult.hpp"
#include "engine/LexicalBackendsAst.hpp"
#include "lexicalbackendslr/generated/Suite/Module.hpp"
#include "lexicalbackendslr/generated/Suite/Table.hpp"
#include "support/CaretOffers.hpp"
#include "support/Checks.hpp"

namespace lexical_backends_cases {

namespace {
using Items = std::vector<std::string>;
void check(const cursiv::Parser& parser, std::string_view text,
           const Items& expected) {
  const auto r = read_clean(parser, text);
  const auto* d = r.valueAs<tlexbackends::Document>();
  const bool same = d && Items(d->items.begin(), d->items.end()) == expected;
  if (!same) show_text("other items", text);
  CHECK(same);
}

// The text behind the first space is one token.
void check_token(const cursiv::Parser& parser, std::string_view text) {
  check(parser, text, {std::string(text.substr(text.find(' ') + 1))});
}

// What a token may also be read as depends on its text alone, not on the other
// readings made since.
void a_kept_token_reads_as_the_same_terminals() {
  using namespace cursiv::engine;
  const auto& tables = tlexbackends::generated::Suite::kTables;
  const std::string_view source = "a:b tag:i";
  cursiv::CstRun tape;
  Machine shared(tables, source, tape, cursiv::kNoCancel);
  std::vector<std::pair<std::uint32_t, Token>> saved;
  for (std::uint32_t mode = 0; mode < tables.modes.size(); ++mode)
    if (const Reader read = tables.modes[mode].read)
      saved.emplace_back(mode, read(shared, shared.src + 4, mode));

  std::set<std::vector<std::uint16_t>> groups;
  for (const auto& [mode, token] : saved) {
    Machine fresh(tables, source, tape, cursiv::kNoCancel);
    const auto expected = tables.modes[mode].read(fresh, fresh.src + 4, mode);
    CHECK(token.begin() == expected.begin());
    CHECK(token.terminal() == expected.terminal() && token.end == expected.end);
    (void)tables.modes[mode].read(shared, shared.src, mode);
    std::vector<std::uint16_t> members;
    for (std::uint16_t term = 0; term < tables.terminalCount; ++term) {
      const bool member = fresh.takes(expected, term);
      CHECK(shared.takes(token, term) == member);
      if (member) members.push_back(term);
    }
    if (members.size() > 1) groups.insert(std::move(members));
  }
  CHECK(groups.size() >= 2);
}

// Words two terminals read alike are told by the token after each, with no
// reading ahead.
void tied_words_are_told_by_the_next_token(const cursiv::Parser& parser) {
  using namespace cursiv::engine;
  std::string text = "tied";
  for (unsigned i = 0; i < 64; ++i) text += " ab( cd=";
  Items items;
  for (unsigned i = 0; i < 64; ++i) items.insert(items.end(), {"ab", "cd"});
  check(parser, text, items);
  const auto& t = tlexbackends::generated::Suite::kTables;
  cursiv::Cst cst(text);
  cursiv::CstBuilder builder(cst);
  Machine m(t, cst.text(), builder.stream(), cursiv::kNoCancel);
  CHECK(run(m, true) == Exit::accepted);
  CHECK(m.explored == 0);
}

void a_capture_closes_what_it_opened(const cursiv::Parser& parser) {
  for (const auto* const text :
       {"swift #\"a\"b\"#", "swift ##\"a\"#b\"##", "swift #\"\"#",
        "suffix ##\"a\"#b\"##tail", "cpp R\"a\"b(content)a\"b\"",
        "cpp R\"(empty delimiter)\"", "multiple ##:abc|##~abc!",
        "overlap <<ABC\nbody\n  AAABC;", "empty <<\nbody\n   ",
        "after <<\nbody\n ; ;", "fast [==[body]=]more]==]", "twin <abc-abc>",
        "guarded-raw ##\"body\"##"})
    check_token(parser, text);
  check(parser, "pair #\"first\"# ; ##\"second\"##",
        {"#\"first\"#", "##\"second\"##"});
  for (const auto* const text :
       {"swift ##\"x\"#", "suffix #\"x\"#wrong", "cpp R\"a\"b(x)a\"c\"",
        "multiple ##:abc|#~abc!", "multiple ##:abc|##~abd!",
        "overlap <<ABC\nbody\n  AB;", "after <<\nbody\n", "twin <abc-abd>",
        "guarded-raw ##\"body\"#"})
    rejects(parser, text);
  for (const std::string& body :
       {std::string(250000, 'x'), std::string(8192, '#')})
    check_token(parser, "swift #\"" + body + "\"#");
  check_token(parser, "swift ##\"" + std::string(100000, '"') + "\"##");
}

void a_guard_reads_a_run(const cursiv::Parser& parser) {
  for (const auto* const text :
       {"counted abcbdbc!", "counted abcbcbcbcbc!", "stopped a!",
        "stopped abcbd!", "stopped abcbcbcbc!", "digits n123_456!",
        "digits n_!", "digits n42!", "chained 42", "empty-guard e",
        "cyclic-guard ca"})
    check_token(parser, text);
  check(parser, "nullable-guard nb", {"n"});
  check(parser, "nullable-guard nab", {"na"});
  for (const auto* const text :
       {"counted abcbc!", "counted abcbcbcbcbcbc!", "counted abcbdbx!",
        "stopped ab!", "stopped abcbcbcbcbc!", "digits nx!", "digits n12é!",
        "digits n123_456x", "chained abc", "chained Z", "chained 42a",
        "nullable-guard n42xb", "empty-guard e42", "cyclic-guard cb"})
    rejects(parser, text);
}

// Checks whether the `<|>` of a text, or the range `<|` and `|>` enclose, is
// offered a token that goes in `items`.
void check_item_offered(const cursiv::Parser& parser, std::string_view marked,
                        bool expected = true) {
  const auto text = cursiv::test::replaceIndices({.text = std::string(marked)});
  const auto [at, resume] =
      text.ranges.empty() ? std::pair(text.singleCaret(), text.singleCaret())
                          : text.ranges.front();
  std::vector<cursiv::NextFeature> next;
  parser.nextFeaturesAt(parser.parse(text.output, cursiv::kNoCancel).cst(), at,
                        resume, next, cursiv::kNoCancel);
  const bool offered = std::ranges::any_of(
      next, [](const auto& f) { return f.propertyName() == "items"; });
  if (offered != expected) show_text("other offers", marked);
  CHECK(offered == expected);
}

void a_caret_is_offered_the_token_a_scanner_may_read(
    const cursiv::Parser& parser) {
  check(parser, "scan:one:D0", {"D0"});
  check(parser, "scan:adjacent:abc D0", {"D0"});
  check(parser, "scan:alternate:abc D0", {"D0"});
  for (const std::string prefix : {"scan:guard:", "scan:after:", "scan:keyed:"})
    check(parser, prefix + "Z;", {"Z"});
  check(parser, "scan:wide:D1x;!", {"D1x;"});
  for (const auto* const text :
       {"scan:one:D0<|>", "scan:adjacent:abc <|D0|>",
        "scan:alternate:abc<| D0|>", "scan:guard:<|>;", "scan:guard:<|>",
        "scan:after:<|Z;|>", "scan:keyed:<|>Z;", "scan:wide:<|>!",
        "scan:keys:<|>:", "scan:keys:<|abc|>:"})
    check_item_offered(parser, text);
  check_item_offered(parser, "scan:adjacent:abc<| D0|>", false);
}

void a_caret_is_offered_what_the_scanners_leave_open(
    const cursiv::Parser& parser) {
  using caret_offers::check_offers;
  // `a` is offered in place of either word, `ab` only where its condition
  // holds.
  for (const std::string prefix : {"scan:choose:: ", "scan:comma::, "}) {
    check(parser, prefix + "ab!", {});
    check_offers(parser, prefix + "<|a|>b!", {"a"});
    check_offers(parser, prefix + "<|ab|>!", {"a"});
  }
  check(parser, "scan:comma::, ab?", {});
  check_offers(parser, "scan:comma::, <|a|>b?", {"a"});
  check_offers(parser, "scan:comma::, <|ab|>?", {"a", "ab"});
  // A scanner whose answer ends before the caret decides the text tried there.
  check_offers(parser, "scan:tie:D1xlong<|>?", {"?"});
  check_offers(parser, "scan:literal:D0<|>?", {"?"});
  // A scanner leaves open only the check that ran it, or one answered from
  // what it found; a spelled terminal is offered by its own spellings alone.
  check_offers(parser, "scan:r<|>", {});
  check_offers(parser, "scan:m<|>", {});
  check_offers(parser, "scan:dash:<|>", {});
  check_offers(parser, "scan:dash:<|>!", {"-"});
  read_clean(parser, "scan:held:D2aa!!");
  read_clean(parser, "scan:held:D2aa;");
  check_offers(parser, "scan:held:D2aa<|!!|>", {"!!", ";"});
  check_offers(parser, "scan:held:D2aa<|;|>", {"!!", ";"});
}

// The values a scanner may also read are not tried in every combination: the
// longest of these texts would take 2^64.
void a_caret_past_many_values_a_scanner_may_read(const cursiv::Parser& parser) {
  using caret_offers::check_offers;
  std::string list = "scan:list:a a,", pairs = "scan:pairs:a:a,",
              calls = "scan:calls:f(";
  for (int items = 0; items <= 64; ++items) {
    if (std::has_single_bit(static_cast<unsigned>(items))) {
      check_offers(parser, list + "b<|>", {","});
      check_offers(parser, list + "?<|>", {});
      check_offers(parser, list + "D0<|,|>", {","});
      check_offers(parser, list + "D0,<|>", {"Data", "ID"});
      check_offers(parser, pairs + "a<|>", {":"});
      check_offers(parser, pairs + "a:b<|>", {","});
      check_offers(parser, pairs + "a:b,<|>", {"Data", "ID"});
      check_offers(parser, calls + "b<|>", {")", ",", "."});
    }
    list += "b,";
    pairs += "a:b,";
    calls += "b,";
  }
}

// One spelling is refused there, the other waits for what follows.
void a_caret_is_offered_a_token_one_spelling_of_which_fits(
    const cursiv::Parser& parser) {
  caret_offers::check_offers(parser, "scan:signed:a<|>", {"Sign"});
}

void a_scan_beside_a_tag_picks_the_token(const cursiv::Parser& parser) {
  for (const auto* const text :
       {"scan:rank:tag:", "scan:pair:tag:", "scan:pair:tag!",
        "scan:reverse:tag:", "scan:reverse:tag!",
        "scan:mixed:tag:", "scan:mixed:tag!m", "scan:mixedtie:tag:m"})
    check(parser, text, {"tag"});
  for (const auto* const text :
       {"scan:mixed:tag!i", "scan:mixed:name:", "scan:mixedtie:tag:i"})
    check(parser, text, {});
}

void a_scan_reads_the_length_its_payload_gives(const cursiv::Parser& parser) {
  // A scan written in a rule is a token of its own.
  check(parser, "scan:bare:D0D0", {"D0", "D0"});
  for (const std::string mode : {"scan:one:", "scan:prefix:", "scan:four:"})
    check(parser, mode + "D5abcdeD2aaD0", {"D5abcde", "D2aa", "D0"});
  for (const std::string mode : {"scan:prefix:", "scan:four:"})
    check(parser, mode + "A0B0C0D0", {"A0", "B0", "C0", "D0"});
  // The whole text behind the case's prefix is one token.
  for (const std::string text :
       {"scan:probe:Z1x", "scan:direct:Z1x", "scan:run:D0D2aa;",
        "scan:optional:D0D1x;", "scan:optional:;", "scan:suffix:D1;;",
        "scan:delimited:[xD1;", "scan:positive:@D1x", "scan:negative:D5abc"})
    check(parser, text, {text.substr(text.find(':', 5) + 1)});
  const std::string binary("\0001\xff", 3);
  check(parser, "scan:binary:" + binary, {binary});
  check(parser, "scan:direct:Z1xmore", {});
  check(parser, "scan:direct:other", {});
  check(parser, "scan:tie:D1x!", {"D1x"});
  check(parser, "scan:tie:D1x?", {"D1x"});
  check(parser, "scan:tie:D1xlong?", {"D1xlong"});
  check(parser, "scan:tie:D1-!", {"D1-"});
  // Only the scanners know how such a text goes on.
  check(parser, "scan:scanned:D1x!", {"D1x"});
  check(parser, "scan:scanned:D1x?", {"D1x"});
  check(parser, "scan:scanned:D1x;?", {"D1x;"});
  check(parser, "scan:literal:D0?", {});
  for (const auto* const text :
       {"scan:one:", "scan:one:D5abc", "scan:prefix:D", "scan:prefix:D5abc",
        "scan:suffix:D1;", "scan:positive:@D5abc", "scan:negative:D1x",
        "scan:invalid:x", "scan:probe:Z5abc", "scan:run:;", "scan:tie:D1xlong!",
        "scan:literal:D0!"})
    rejects(parser, text);
}

void a_long_run_of_scans_is_one_token_only_with_its_end(
    const cursiv::Parser& parser) {
  const Items tokens(32768, "D0");
  std::string frames;
  for (const auto& token : tokens) frames += token;
  for (const std::string mode : {"scan:retry:", "scan:either:"}) {
    check(parser, mode + frames, tokens);
    check(parser, mode + frames + ";D0", {frames + ";", "D0"});
  }
  check(parser, "scan:loop:" + frames, tokens);
  check(parser, "scan:loop:" + frames + "A0D0", {frames + "A0", "D0"});
}
}  // namespace

void run(const cursiv::Parser& parser) {
  a_kept_token_reads_as_the_same_terminals();
  tied_words_are_told_by_the_next_token(parser);
  a_capture_closes_what_it_opened(parser);
  a_guard_reads_a_run(parser);
  a_caret_is_offered_the_token_a_scanner_may_read(parser);
  a_caret_is_offered_what_the_scanners_leave_open(parser);
  a_caret_past_many_values_a_scanner_may_read(parser);
  a_caret_is_offered_a_token_one_spelling_of_which_fits(parser);
  a_scan_beside_a_tag_picks_the_token(parser);
  a_scan_reads_the_length_its_payload_gives(parser);
  a_long_run_of_scans_is_one_token_only_with_its_end(parser);
}

}  // namespace lexical_backends_cases

namespace lexical_captures_cases {

namespace {
// The text behind the case's prefix is one token.
void check(const cursiv::Parser& parser, std::string_view source) {
  const std::string input = "capture:" + std::string(source);
  const auto result = read_clean(parser, input);
  const auto* node = result.valueAs<tcaptures::Node>();
  const auto body = source.substr(source.find(':') + 1);
  if (!node || node->text != body) show_text("other token", input);
  CHECK(node && node->text == body);
}
}  // namespace

void run(const cursiv::Parser& parser) {
  for (const std::string source : {"branch:##:##!",
                                   "branch:==~==!",
                                   "guard:##|##!",
                                   "negative:##|##!",
                                   "own:==:==!",
                                   "local:##|==:==:##!",
                                   "shadow:##|==:==##!",
                                   "redefined:#=@=@!",
                                   "helper:##|(==:==)|##!",
                                   "recursive:##|(==:==)|##!",
                                   "recursive:##|(==:==)/(=:=)|##!",
                                   "inline:##|(==:==)|==!",
                                   "nested:##|(=:(==::==):=)|##!",
                                   "probe:<==:==>",
                                   "echo:aa",
                                   "echo:\xE9\xE9",
                                   "echo:\xE2\xE2",
                                   "doubled:aa",
                                   "doubled:aaaaaa",
                                   "line:ab\nab",
                                   "line:\xE9\n\xE9",
                                   "line:\xC3\n\xC3",
                                   "namesakes:abab",
                                   "slots:abab"})
    check(parser, source);
  for (const auto* const source : {R"(raw:#"text"#)", R"(raw:##"a\##"b"##)",
                                   R"(raw:##"a\##(#"inner"#)b"##)",
                                   R"(raw:#"a\#(##"inner\##"quote"##)b"#)"})
    check(parser, source);
  for (const std::string source : {"branch:##:#!",
                                   "branch:==~=!",
                                   "guard:##|#!",
                                   "negative:##|##x!",
                                   "own:==:=!",
                                   "local:##|==:=:##!",
                                   "shadow:##|==:=##!",
                                   "redefined:#=@=#!",
                                   "helper:##|(==:==)|==!",
                                   "recursive:##|(==:==)|==!",
                                   "inline:##|(==:==)|##!",
                                   "nested:##|(=:(==::=):=)|##!",
                                   "probe:<==:=>",
                                   "echo:ab",
                                   "echo:\xE9",
                                   "echo:\xE2",
                                   "doubled:aaa",
                                   "line:\xE9\nx",
                                   "line:\xE9",
                                   "namesakes:abbb",
                                   "slots:abbb"})
    rejects(parser, "capture:" + source);
  rejects(parser, std::string("capture:echo:\xE9") + "a");
  rejects(parser, R"(capture:raw:##"a\##"b"#)");
  check(parser, "raw:##\"" + std::string(100000, 'x') + "\"##");
  check(parser, "raw:##\"" + std::string(8192, '#') + "\"##");
  // Marks of each length from one start share what the text repeats of it.
  check(parser, "doubled:" + std::string(1 << 20, 'a'));
  rejects(parser, "capture:line:" + std::string(1 << 18, 'x'));
}

}  // namespace lexical_captures_cases

namespace lexical_through_cases {

namespace {
// `body` is the token, `after` the text behind it.
void check(const cursiv::Parser& parser, const std::string& prefix,
           const std::string& body, std::string_view after = {}) {
  const std::string input = "capture:" + prefix + body + std::string(after);
  const auto r = read_clean(parser, input);
  const auto* node = r.valueAs<tthrough::Node>();
  if (!node || node->text != body) show_text("other token", input);
  CHECK(node && node->text == body);
}

void refuses(const cursiv::Parser& parser, const std::string& source) {
  rejects(parser, "capture:" + source);
}

void a_token_goes_through_its_closer(const cursiv::Parser& parser) {
  check(parser, "guarded:", "/* ENDING END");
  check(parser, "guarded:", "/*END");
  refuses(parser, "guarded:/*ENDING");
  check(parser, "quoted:", "'ab'", "+'");
  check(parser, "quoted:", "'ab\n", "+'");
  check(parser, "manual:", "/**/");
  check(parser, "manual:", "/* *almost/ closed */");
  refuses(parser, "manual:/*unfinished");
  refuses(parser, "manual:/**/trailing*/");
  check(parser, "folded:", "[ender EnD");
  check(parser, "folded:", "[EnD");
  refuses(parser, "folded:[Ender");
  check(parser, "named:", "/* x */");
  check(parser, "named:", "/**/");
  refuses(parser, "named:/* x");
  refuses(parser, "named:/* x */ y */");
}

// A refused closing bracket leaves the token's text available to recovery.
void a_refused_closer_is_repaired_as_the_token(const cursiv::Parser& parser) {
  check(parser, "bracket:", "[abc]");
  for (const std::string body :
       {"[abcdefghijklmnop]x]", "[abcdefghijklmnop]x"}) {
    const std::string prefix = "capture:bracket:";
    const std::string input = prefix + body;
    const auto repaired = parser.parse(input, cursiv::kNoCancel);
    const auto* node = repaired.valueAs<tthrough::Node>();
    CHECK(repaired.accepted && node && node->text == body);
    CHECK(repaired.diagnostics.size() == 1);
    for (const auto& d : repaired.diagnostics)
      CHECK(d.kind == cursiv::DiagnosticKind::Replaced &&
            d.begin == prefix.size() && d.end == input.size());
  }
}

void the_first_closer_ends_the_token(const cursiv::Parser& parser) {
  check(parser, "choice:", "[oneSTOP");
  check(parser, "choice:", "[twoEND");
  refuses(parser, "choice:[none");
  for (const std::string body : {"[oneSTOP", "[twoEND", "[three"})
    check(parser, "first:", body, "tail");
  refuses(parser, "first:[oneSTOPextraENDtail");
  check(parser, "endchoice:", "[unterminated");
  check(parser, "endchoice:", "[closedSTOP");
  check(parser, "end:", "[body");
  check(parser, "end:", "[");
  check(parser, "nullable:", "[");
  check(parser, "nullable:", "[]");
  refuses(parser, "nullable:[x]");
}

// A closer that ends inside a longer one, or begins it, gives way to it where
// the longer one closes.
void the_longest_closer_at_one_place_closes(const cursiv::Parser& parser) {
  check(parser, "inside:", "[xaab");
  check(parser, "inside:", "[xa");
  check(parser, "inside:", "[aab");
  refuses(parser, "inside:[xaa");
  refuses(parser, "inside:[xaac");
  check(parser, "begun:", "[xa");
  check(parser, "begun:", "[xabc");
  check(parser, "begun:", "[xa", "bza");
  refuses(parser, "begun:[xab");
  check(parser, "begunend:", "[xa");
  check(parser, "begunend:", "[xabc");
  check(parser, "begunend:", "[xq");
  check(parser, "begunend:", "[xa", "b");
}

void a_closer_looked_at_stays_out_of_the_token(const cursiv::Parser& parser) {
  check(parser, "ahead:", "%x", "STOPPED");
  check(parser, "ahead:", "%STOPSTOPPE", "STOPPED");
  refuses(parser, "ahead:%xSTOPPE");
}

void a_heredoc_ends_at_its_label_alone(const cursiv::Parser& parser) {
  for (const std::string prefix : {"heredoc:", "explicit:"}) {
    check(parser, prefix, "<<<TAG\nTAG");
    check(parser, prefix, "<<<TAG\nbody\n  TAG");
    check(parser, prefix, "<<<TAG\nTAGsuffix\nTAG_\nTAG2\nTAG");
    refuses(parser, prefix + "<<<TAG\nTAGsuffix");
    refuses(parser, prefix + "<<<TAG\nbody\nOTHER");
    check(parser, prefix, "<<<TAG\n" + std::string(100000, 'x') + "\nTAG");
  }
  check(parser, "padding:", "<<<TAG\nbody\n \t TAG");
}

void a_token_ends_at_the_first_repeat_of_its_mark(
    const cursiv::Parser& parser) {
  check(parser, "same:", "==:body==");
  check(parser, "same:", "=:body=");
  refuses(parser, "same:==:body=");
  check(parser, "empty:", ":");
  check(parser, "empty:", "#:body#");
  refuses(parser, "empty::body");
  // Marks and bodies drawn from two bytes.
  std::uint32_t seed = 1;
  const auto draw = [&](std::uint32_t n) {
    seed = seed * 1103515245u + 12345u;
    return (seed >> 16) % n;
  };
  for (int round = 0; round < 2000; ++round) {
    std::string mark(1 + draw(6), '='), body(draw(24), '=');
    for (std::string* text : {&mark, &body})
      for (char& c : *text) c = draw(2) != 0 ? 'x' : '=';
    const std::string token = mark + ":" + body + mark;
    for (const std::string prefix : {"same:", "twice:"}) {
      if ((body + mark).find(mark) == body.size())
        check(parser, prefix, token);
      else
        refuses(parser, prefix + token);
    }
  }
}

void a_long_mark_is_searched_in_linear_time(const cursiv::Parser& parser) {
  // The body repeats all but the last byte of a 1 MiB mark: each place reads
  // again only the bytes no place before it read.
  const std::string mark(std::size_t{1} << 20, '=');
  for (const std::string prefix : {"same:", "twice:"})
    check(parser, prefix, mark + ":" + mark.substr(1) + "x" + mark);
  // The places a long mark may repeat at are asked from the furthest back.
  const std::string half(std::size_t{1} << 19, '=');
  check(parser, "resumed:", half + "x:" + half + half + "x");
  check(parser, "resumed:", "=x:=(=)=x");
  refuses(parser, "resumed:=x:==");
}

void a_closer_opens_on_a_whole_scalar(const cursiv::Parser& parser) {
  for (const std::string prefix : {"char-fast:", "char-explicit:"}) {
    check(parser, prefix, "<=>\xA9=");
    for (const std::string scalar : {"é", "\xE0\xAA\xA9", "\xF0\x90\x80\xA9"}) {
      refuses(parser, prefix + "<=>" + scalar + "=");
      check(parser, prefix, "<=>" + scalar + "=\xA9=");
    }
    check(parser, prefix, "<=>\xC0\xA9=");
    check(parser, prefix, "<=>\xED\xA0\xA9=");
    const std::string mark(129, '=');
    refuses(parser, prefix + "<" + mark + ">é" + mark);
    check(parser, prefix, "<" + mark + ">é" + mark + "\xA9" + mark);
  }
  check(parser, "char-rec:", "=>\xA9=");
  refuses(parser, "char-rec:=>é=");
  check(parser, "char-rec:", "=>é=\xA9=");
  for (const std::string prefix :
       {"char-pad:", "char-pad-explicit:", "char-pad-rec:"}) {
    check(parser, prefix, "<=>\xA9 =");
    refuses(parser, prefix + "<=>é =");
    check(parser, prefix, "<=>é =\xA9 =");
  }
  check(parser, "char-mark:", "<\xA9>\xA9!");
  refuses(parser, "char-mark:<\xA9>é!");
  check(parser, "char-mark:", "<\xA9>é!\xA9!");
  check(parser, "char-split:", "<=é=");
}

// A failed closing probe must not publish its new capture: the other
// alternative still needs the original `#` mark, which survives afterwards.
void a_failed_closer_keeps_the_mark(const cursiv::Parser& parser) {
  check(parser, "writing:", "#[body]==:==");
  check(parser, "writing:", "#[body]==x}#:#");
  refuses(parser, "writing:#[body]==x}==:==");
}
}  // namespace

void run(const cursiv::Parser& parser) {
  a_token_goes_through_its_closer(parser);
  a_refused_closer_is_repaired_as_the_token(parser);
  the_first_closer_ends_the_token(parser);
  the_longest_closer_at_one_place_closes(parser);
  a_closer_looked_at_stays_out_of_the_token(parser);
  a_heredoc_ends_at_its_label_alone(parser);
  a_token_ends_at_the_first_repeat_of_its_mark(parser);
  a_long_mark_is_searched_in_linear_time(parser);
  a_closer_opens_on_a_whole_scalar(parser);
  a_failed_closer_keeps_the_mark(parser);
}

}  // namespace lexical_through_cases

namespace rule_through_cases {

namespace {

void check(const cursiv::Parser& parser, std::string_view source,
           std::string_view expected) {
  const std::string input = "rule:" + std::string(source);
  const auto r = read_clean(parser, input);
  const auto* node = r.valueAs<trulethrough::Node>();
  same_text(input, node ? node->text : "<no node>", expected);
}

}  // namespace

void run(const cursiv::Parser& parser) {
  check(parser, "block /* a  b */", "/* a  b */");
  check(parser, "block\n/*\n*/", "/*\n*/");
  check(parser, "open /* x */", "/* x */");
  check(parser, "open /* unfinished", "/* unfinished");
  check(parser, "first <a> x", "<a>");
  check(parser, "bracket [[x]]", "[[x]]");
  check(parser, "bracket [==[a]=]b]==]", "[==[a]=]b]==]");
  check(parser, "either 'q'", "'q'");
  check(parser, "either abc", "abc");
  check(parser, "peek <a>", "<a>");
  check(parser, "unless ac", "ac");
  check(parser, "unless abc", "abc");
  for (const auto* const source :
       {"rule:block /* a */ b", "rule:block /* unfinished",
        "rule:first <a> y> x", "rule:bracket [=[x]==]", "rule:either 'q",
        "rule:many 'a' 'b", "rule:peek <a", "rule:unless ab"})
    rejects(parser, source);

  const auto many = read_clean(parser, "rule:many 'a' 'b'   'c'");
  const auto* node = many.valueAs<trulethrough::Node>();
  CHECK(node &&
        node->parts == std::vector<std::string_view>{"'a'", "'b'", "'c'"});
  CHECK(read_clean(parser, "rule:many").valueAs<trulethrough::Node>());
}

}  // namespace rule_through_cases

int main() {
  const auto parser = tlexbackends::generated::Suite::createParser();
  lexical_backends_cases::run(*parser);
  lexical_captures_cases::run(*parser);
  lexical_through_cases::run(*parser);
  rule_through_cases::run(*parser);
  return cursiv::test::report("LexicalBackends_integration_test");
}
