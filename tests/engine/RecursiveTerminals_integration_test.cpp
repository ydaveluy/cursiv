#include <initializer_list>
#include <string>
#include <string_view>
#include <vector>

#include "cursiv/Check.hpp"
#include "cursiv/engine/parser/Machine.hpp"
#include "cursiv/engine/parser/Parse.hpp"
#include "cursiv/parser/Parser.hpp"
#include "cursiv/syntax-tree/CstBuilder.hpp"
#include "cursiv/syntax-tree/ParseResult.hpp"
#include "engine/RecursiveTerminalsGrammar.hpp"
#include "lexicalbackendslr/generated/Suite/Module.hpp"
#include "lexicalbackendslr/generated/Suite/Table.hpp"
#include "support/Checks.hpp"

namespace {
std::string repeated(std::string_view text, unsigned count) {
  std::string out;
  for (unsigned i = 0; i < count; ++i) out += text;
  return out;
}
}  // namespace

namespace recursive_terminals_cases {

namespace {

using Texts = std::initializer_list<std::string_view>;

void check(const cursiv::Parser& parser, std::string_view text) {
  CHECK(read_clean(parser, text).valueAs<trecursive::Node>() != nullptr);
}

void check(const cursiv::Parser& parser, Texts read, Texts refused) {
  for (const auto text : read) check(parser, text);
  for (const auto text : refused) rejects(parser, text);
}

void a_group_nests_in_itself(const cursiv::Parser& parser) {
  check(parser,
        {"comment:/**/!", "comment:/* /* x */ /* y */ */!",
         "comment:/*/*/**/*/*/!", "code:{}!", "code:{\"}{\" {\"}\"}}!",
         "code:{\"escaped \\\" }\"}!", "unicode:λω!", "unicode:λλωω!", "(())"},
        {"comment:/* /* x */!", "comment:/* unclosed!", "comment:/**/x/**/!",
         "code:{\"unclosed}!", "code:{{}!", "unicode:x!", "unicode:δω!",
         "unicode:", "("});
  // Two groups that name each other.
  check(parser, {"mutual:()!", "mutual:([([x])])!"},
        {"mutual:([x)!", "mutual:((x))!"});
  // A group the end of the text closes too.
  check(parser,
        {"open:<*", "open:<* x", "open:<* <* x *> y", "open:<* <* x *> y *>"},
        {});
}

void a_call_leaves_its_caller_what_it_needs(const cursiv::Parser& parser) {
  check(parser,
        {"continuation:aab!", "continuation:ab!", "continuation:abb!",
         "optional:q!", "optional:nnq!"},
        {"continuation:aa!"});
}

void a_group_is_repeated(const cursiv::Parser& parser) {
  check(parser,
        {"many:z!", "many:{}{{}}z!", "some:{}z!", "exact:{}{}z!",
         "through:{} body!", "through:{{}}!", "emptyopen:;", "emptyopen:a;",
         "emptyopen:;a;"},
        {"some:z!", "exact:{}z!", "exact:{}{}{}z!", "through:{}",
         "emptyopen:", "emptyopen:x"});
}

void a_condition_asks_for_a_group(const cursiv::Parser& parser) {
  check(
      parser,
      {"asserted:{{}}!", "checked:((()))!", "unfollowed:((()))!", "refused:b!",
       "positive:@/* /* */ */", "negative:~/* /* */", "negative:~plain",
       "guardonly:#(())", "dataonly:b()", "dataonly:b(())"},
      {"asserted:{{}!", "asserted:x!", "asserted:", "checked:(()!",
       "unfollowed:(())#!", "refused:{}!", "positive:@/* /* */",
       "negative:~/**/", "guardonly:#(()", "dataonly:b(x)", "dataonly:b(()"});
}

void a_group_closes_with_what_its_opening_marked(const cursiv::Parser& parser) {
  check(parser,
        {"marked:<==>{{}}==;", "markclass:<=>=;", "markclass:<->-;",
         "marklit:<#>#;", "echo:<-->body]--;", "echo:<->]-;x<-->]--;",
         "paddecho:<->]-;", "paddecho:<->]---;", "emptyecho:<>] ",
         "emptyecho:<>]   ", "altecho:<aa:]bbbaa;", "altecho:(bb:]aaabb;",
         "altecho:<a:]a;x(b:]ab;"},
        {"marked:<==>{{}}=;", "markclass:<=>-;", "markclass:<==>==;",
         "marklit:<#>=;", "echo:<-->body]-;", "paddecho:<->];", "emptyecho:<>]",
         "altecho:<aa:]bbba;", "altecho:(bb:]aaab;"});
}

void the_delimiters_of_a_group_may_overlap(const cursiv::Parser& parser) {
  check(parser,
        {"same:<<!", "longclose:xyyy!", "opener:ab!", "multi:{|(|x|}|)!"},
        {"same:<<<<!", "shortclose:xyyy!", "opener:aabb!", "multi:{|(|x|}!"});
}

// `#![` is no directive: the node stays without a text.
void a_directive_stops_before_a_bracket(const cursiv::Parser& parser) {
  check(parser, "directive:#!/bin/sh");
  for (const auto text :
       {"directive:#![", "directive:#! [", "directive:#!/*a/*b*/c*/ ["}) {
    const auto r = read_clean(parser, text);
    const auto* node = r.valueAs<trecursive::Node>();
    CHECK(node && node->text.empty());
  }
}

// `{|` opens a bar where no group may follow, though a group begins alike.
void a_group_is_read_only_where_it_may_follow(const cursiv::Parser& parser) {
  for (const auto& [text, expected] :
       {std::pair{"barred:x{|x|}!", "x{|x|}"}, std::pair{"barred:x!", "x"},
        std::pair{"barcode:x{|x|}!", "x"}}) {
    const auto r = read_clean(parser, text);
    const auto* node = r.valueAs<trecursive::Node>();
    CHECK(node && node->text == expected);
  }
}

void two_groups_keep_their_own_texts(const cursiv::Parser& parser) {
  const auto r = read_clean(parser, "pair:/**/x/* /* */ */");
  const auto* node = r.valueAs<trecursive::Node>();
  CHECK(node &&
        node->parts == std::vector<std::string_view>{"/**/", "/* /* */ */"});
}

// A nested comment the text ends inside is read as one up to the end.
void an_open_group_is_repaired_as_one(const cursiv::Parser& parser) {
  const std::string_view text = "comment:/* /* x */ y";
  const auto r = parser.parse(text, cursiv::kNoCancel);
  const auto* node = r.valueAs<trecursive::Node>();
  CHECK(r.accepted && node && node->text == text.substr(text.find("/*")));
  CHECK(!r.diagnostics.empty() && r.diagnostics[0].begin == text.find("/*"));
}

void a_long_group_is_read(const cursiv::Parser& parser) {
  check(parser,
        "comment:" + repeated("/*", 100000) + repeated("*/", 100000) + "!");
  // One thread reads a long comment within the work bound of its bytes.
  check(parser, "comment:/*" + repeated("a*", 600000) + "*/!");
  check(parser, "unicode:" + repeated("λ", 2000) + repeated("ω", 2000) + "!");
  const std::string mark(2048, '-');
  rejects(parser, "echo:<" + mark + ">" + mark + "!");
  check(parser, "echo:<" + mark + ">]" + mark + ";");
  // The searches of a token share what they read: a group nested 20000 deep
  // that checks each level before reading it reads in linear time.
  for (const std::string prefix : {"checked:", "unfollowed:"})
    check(parser,
          prefix + std::string(20000, '(') + std::string(20000, ')') + "!");
}

void check_window(std::string_view prefix, std::string_view text,
                  unsigned width, bool recognized, bool atCut) {
  using namespace cursiv::engine;
  const auto& t = tlexbackends::generated::Suite::kTables;
  const std::string source = std::string(prefix) + std::string(text);
  cursiv::Cst cst(source);
  cursiv::CstBuilder builder(cst);
  Machine m(t, source, builder.stream(), cursiv::kNoCancel);
  const char* begin = m.src + prefix.size();
  m.read_to(begin, t.terminalCount);
  CHECK(t.drive(m) == Exit::refused);
  m.read_to(begin + width, t.terminalCount);
  const auto answer = m.on_text([&] {
    return m.walk(begin, t.stateMode[m.under()], 1, begin).terminal() !=
           t.terminalCount;
  });
  CHECK(answer.value == recognized && answer.atCut == atCut);
}

void a_stop_reaches_a_long_token(const cursiv::Parser& parser) {
  using namespace cursiv::engine;
  const auto& t = tlexbackends::generated::Suite::kTables;
  const std::string text =
      "continuation:" + std::string(8000, 'a') + std::string(8000, 'b') + "!";
  check(parser, text);
  cursiv::CancellationTokenSource stop;
  const auto token = stop.get_token();
  {
    cursiv::Cst cst(text);
    cursiv::CstBuilder builder(cst);
    Machine m(t, text, builder.stream(), token);
    const char* const begin = m.src + std::string_view("continuation:").size();
    m.read_to(begin, t.terminalCount);
    CHECK(t.drive(m) == Exit::refused);
    m.read_to(m.end, t.terminalCount);
    // Requested before the token is read: its reading stops.
    stop.request_stop();
    bool cancelled = false;
    try {
      (void)m.walk(begin, t.stateMode[m.under()], 1, begin);
    } catch (const cursiv::OperationCancelled&) {
      cancelled = true;
    }
    CHECK(cancelled);
  }
  cursiv::Cst cst;
  try {
    parse({t, tlexbackends::generated::Suite::kAst,
           tlexbackends::generated::Suite::kGrammar},
          text, cst, token);
    CHECK(false);
  } catch (const cursiv::OperationCancelled&) {
    CHECK(cst.text().empty());
  }
}

}  // namespace

void run(const cursiv::Parser& parser) {
  a_group_nests_in_itself(parser);
  a_call_leaves_its_caller_what_it_needs(parser);
  a_group_is_repeated(parser);
  a_condition_asks_for_a_group(parser);
  a_group_closes_with_what_its_opening_marked(parser);
  the_delimiters_of_a_group_may_overlap(parser);
  a_directive_stops_before_a_bracket(parser);
  two_groups_keep_their_own_texts(parser);
  a_group_is_read_only_where_it_may_follow(parser);
  an_open_group_is_repaired_as_one(parser);
  a_long_group_is_read(parser);
  check_window("comment:", "/* a */!", 5, false, true);
  check_window("comment:", "/* a */!", 8, true, false);
  check_window("scan:one:", "D1xD1y", 2, false, true);
  check_window("scan:one:", "D1xD1y", 4, true, true);
  a_stop_reaches_a_long_token(parser);
}

}  // namespace recursive_terminals_cases

namespace lex_right_linear_cases {

namespace {

// `body` is the token, `after` the text behind it.
void check(const cursiv::Parser& parser, const std::string& prefix,
           const std::string& body, std::string_view after = {}) {
  const std::string source =
      "rightlinear:" + prefix + body + std::string(after);
  const auto r = read_clean(parser, source);
  const auto* node = r.valueAs<trightlinear::Node>();
  if (!node || node->text != body) show_text("other token", source);
  CHECK(node && node->text == body);
}

void refuses(const cursiv::Parser& parser, const std::string& text) {
  rejects(parser, "rightlinear:" + text);
}

void a_terminal_repeats_by_calling_itself(const cursiv::Parser& parser) {
  for (unsigned n = 1; n <= 12; ++n) {
    check(parser, "run:", std::string(n, 'a'));
    check(parser, "alternative:", std::string(n, 'c'));
    check(parser, "reversed:", std::string(n, 'd'));
    check(parser, "counted:", std::string(n, 'e'));
    check(parser, "suffix:", std::string(n + 1, 'a') + "!");
    check(parser, "wrapped:", "#" + std::string(n, 'a') + "#");
    check(parser, "sequence:", repeated("ab", n));
    check(parser, "seqalt:", repeated("ab", n));
    check(parser, "unicode:", repeated("λ😀", n));
  }
  check(parser, "variable:", "xyxxxyxxy");
  check(parser, "bigcount:", std::string(100000, 'z'));
  check(parser, "run:", std::string(100000, 'a'));
  check(parser, "alternative:", std::string(100000, 'c'));
  check(parser, "sequence:", repeated("ab", 50000));
  for (const auto* const text :
       {"run:", "sequence:", "ambiguous:", "alternative:", "reversed:",
        "seqalt:", "unicode:", "counted:", "variable:", "sequence:aba",
        "suffix:a!", "wrapped:#aaa@"})
    refuses(parser, text);
}

void an_ambiguous_terminal_is_read_whole(const cursiv::Parser& parser) {
  for (const auto* const text : {"a", "ab", "aab", "aba", "abab", "abaab"})
    check(parser, "ambiguous:", text);
  for (const auto* const text : {"ab!", "abb!", "aabb!", "abab!"})
    check(parser, "ambsuffix:", text);
}

// A terminal the matcher reads by several branches is read by the one that
// reads furthest.
void the_furthest_branch_gives_the_token(const cursiv::Parser& parser) {
  check(parser, "tagged:", "tag", ":()");
  check(parser, "tagged:", "tag", ";()");
  check(parser, "banged:", "b!", ";");
  check(parser, "banged:", "b", ";");
  check(parser, "switched:", "off", ";");
  check(parser, "switched:", "on", ";");
}

void terminals_on_a_cycle_read_their_other_arms(const cursiv::Parser& parser) {
  check(parser, "ping:", "i");
  check(parser, "ping:", "o");
  refuses(parser, "ping:io");
  // A word of any level is read through the levels before it.
  for (const auto* const text : {"k0", "l0", "k5", "l7"})
    check(parser, "level:", text);
  refuses(parser, "level:k8");
  // Each terminal of the ring reads its own keyword, the other's and the nest.
  for (const auto* const text : {"ra", "rb", "(())"})
    check(parser, "ring:", text);
  for (const auto* const text : {"ring:rbx", "ring:(()", "ring:q"})
    refuses(parser, text);
}

void each_call_keeps_its_own_marks_and_guards(const cursiv::Parser& parser) {
  for (const auto* const text : {"mmm", "msm", "mmsm"})
    check(parser, "marked:", text);
  check(parser, "guarded:", "ggg");
  check(parser, "end:", "q");
  check(parser, "nested:", "((()))");
  for (const auto* const text :
       {"marked:mss", "guarded:gx", "end:qq", "nested:((())"})
    refuses(parser, text);
}

void a_terminal_is_read_within_its_work_bound(const cursiv::Parser& parser) {
  check(parser, "odd:", "aaa");
  refuses(parser, "odd:aa");
  check(parser, "odd:", std::string(1001, 'a'));
  // Every call ends at every other place: past its work bound, the terminal
  // is not read.
  refuses(parser, "odd:" + std::string(16001, 'a'));
  // Each end of the capture reads the rest again: the bytes it reads count.
  const std::string few = repeated("ab", 500), many = repeated("ab", 4000);
  check(parser, "recapture:", few + "z" + few);
  refuses(parser, "recapture:" + many + "z" + many);
}

// A condition asked again where its terminal is being read does not hold.
void a_condition_may_ask_for_its_own_terminal(const cursiv::Parser& parser) {
  check(parser, "selfasked:", "on");
  check(parser, "selfread:", "on");
  check(parser, "led:", "aab");
  check(parser, "asked:", "()q");
  refuses(parser, "selfasked:a");
  refuses(parser, "selfread:onx");
  // Read alone or after another terminal, the same text gets the same answer.
  for (const auto* const text : {"torn:a!?", "tornends:a!?", "swapped:a!"})
    refuses(parser, text);
  check(parser, "held:", "abc!");
  const std::string nest = std::string(2000, '(') + std::string(2000, ')');
  check(parser, "selfnested:", "s" + nest);
  check(parser, "opening:", nest);
  check(parser, "selflevels:", nest);
  check(parser, "pairs:", repeated("ab", 2000) + "!");
}

// Two branches of a terminal that read the same text give a token of that
// terminal alone.
void a_terminal_does_not_tie_with_itself() {
  using namespace cursiv::engine;
  const auto& t = tlexbackends::generated::Suite::kTables;
  const std::string source = "rightlinear:banged:b;";
  cursiv::Cst cst(source);
  cursiv::CstBuilder builder(cst);
  Machine m(t, source, builder.stream(), cursiv::kNoCancel);
  const char* const begin =
      m.src + std::string_view("rightlinear:banged:").size();
  m.read_to(begin, t.terminalCount);
  CHECK(t.drive(m) == Exit::refused);
  m.read_to(m.src + source.size(), t.terminalCount);
  const Token token = m.walk(begin, t.stateMode[m.under()], 1, begin);
  CHECK((token.end == begin + 1 && !token.hasGroup()));
}
}  // namespace

void run(const cursiv::Parser& parser) {
  a_terminal_repeats_by_calling_itself(parser);
  an_ambiguous_terminal_is_read_whole(parser);
  the_furthest_branch_gives_the_token(parser);
  terminals_on_a_cycle_read_their_other_arms(parser);
  each_call_keeps_its_own_marks_and_guards(parser);
  a_terminal_is_read_within_its_work_bound(parser);
  a_condition_may_ask_for_its_own_terminal(parser);
  a_terminal_does_not_tie_with_itself();
}

}  // namespace lex_right_linear_cases

int main() {
  const auto parser = tlexbackends::generated::Suite::createParser();
  recursive_terminals_cases::run(*parser);
  lex_right_linear_cases::run(*parser);
  return cursiv::test::report("RecursiveTerminals_integration_test");
}
