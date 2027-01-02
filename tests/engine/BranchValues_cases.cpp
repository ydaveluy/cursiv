#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdio>
#include <string>
#include <string_view>
#include <vector>

#include "branchvalueslr/generated/Suite/Module.hpp"
#include "cursiv/Check.hpp"
#include "cursiv/grammar/NextFeature.hpp"
#include "cursiv/parser/Parser.hpp"
#include "cursiv/syntax-tree/ParseResult.hpp"
#include "engine/BranchValuesGrammar.hpp"
#include "support/Checks.hpp"

namespace branch_values_cases {

// One boolean three ways, as documented, plain and inline alternatives: the
// same tree, the same records but for the rule, the same words at the carets.

namespace {

using namespace tbranch;

const cursiv::Parser& parser() {
  static const auto instance = tbranch::generated::Suite::createParser();
  return *instance;
}

std::string flag_of(const ast::Item& i) { return i.flag ? "true" : "false"; }
std::string other_of(const ast::Item& i) { return std::string(i.other); }
std::string count_of(const ast::Item& i) { return std::to_string(i.count); }
std::string reading_of(const ast::Item& i) {
  return i.reading.value ? std::to_string(*i.reading.value) : "none";
}
// The name, the size or the flag.
std::string value_of(const ast::Item& i) {
  if (!i.other.empty()) return std::string(i.other);
  if (i.size == ast::Size::none) return flag_of(i);
  return i.size == ast::Size::small ? "small" : "large";
}

// Checks each item as `name=value`, `show` giving the value. `clean ` leads a
// document read as written, not one the parse repaired.
void built(std::string_view text, std::string_view want,
           std::string (*show)(const ast::Item&)) {
  const auto r = parser().parse(text, cursiv::kNoCancel);
  std::string got = clean(r) ? "clean " : "";
  if (const auto* const in = r.valueAs<ast::Items>())
    for (const ast::Item* const i : in->items)
      got += std::string(i->name) + '=' + show(*i) + ' ';
  same_text(text, got, want);
}

// What may replace the word at the caret, as a completion asks: spellings,
// and the names of terminals that have none, each with the member it fills.
std::vector<std::string> features(const cursiv::Parser& parser,
                                  std::string_view prefix,
                                  std::string_view body, std::size_t caret) {
  const auto word = [](char c) {
    return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_';
  };
  std::size_t from = caret, to = caret;
  while (from > 0 && word(body[from - 1])) --from;
  while (to < body.size() && word(body[to])) ++to;
  const std::string text = std::string(prefix) + std::string(body);
  const cursiv::ParseResult parsed = parser.parse(text, cursiv::kNoCancel);
  std::vector<cursiv::NextFeature> next;
  parser.nextFeaturesAt(parsed.cst(),
                        static_cast<cursiv::TextOffset>(prefix.size() + from),
                        static_cast<cursiv::TextOffset>(prefix.size() + to),
                        next, cursiv::kNoCancel);
  std::vector<std::string> out;
  const auto& g = parser.getGrammar();
  for (const cursiv::NextFeature& f : next) {
    const std::string member = ':' + std::string(f.propertyName());
    const auto spellings = g.terminalSpellings(f.feature);
    for (const std::string_view spelled : spellings)
      out.push_back(std::string(spelled) + member);
    if (spellings.empty())
      out.push_back(std::string(g.terminalName(f.feature)) + member);
  }
  std::sort(out.begin(), out.end());
  out.erase(std::unique(out.begin(), out.end()), out.end());
  return out;
}

std::string show(const std::vector<std::string>& entries) {
  std::string out;
  for (const std::string& e : entries) out += ' ' + e;
  return out;
}

// Compare documented, plain and inline alternatives at every caret.
void same_carets(std::string_view document) {
  std::size_t asked = 0, agreed = 0;
  for (std::size_t cut = 0; cut <= document.size(); ++cut) {
    const std::string_view body = document.substr(0, cut);
    for (std::size_t at = 0; at <= body.size(); ++at) {
      const auto a = features(parser(), "doc:", body, at);
      const auto b = features(parser(), "rule:", body, at);
      const auto c = features(parser(), "inline:", body, at);
      ++asked;
      agreed += a == b && a == c;
      if (a != b || a != c)
        std::printf("[%.*s] at %zu\n  doc: %s\n  rule:  %s\n  inline:%s\n",
                    static_cast<int>(body.size()), body.data(), at,
                    show(a).c_str(), show(b).c_str(), show(c).c_str());
    }
  }
  CHECK(agreed == asked);
}

// What an editor reads of each record that names a rule or a member: its
// text, the rule and the member. The words `as` reads keep the record of the
// rule around them.
void records(std::string_view text, std::string_view want) {
  const auto r = parser().parse(text, cursiv::kNoCancel);
  const cursiv::Cst& cst = r.cst();
  const auto& g = parser().getGrammar();
  std::string got;
  for (cursiv::NodeId id = 0; id < cst.size(); ++id) {
    const cursiv::CstNode& n = cst[id];
    const std::string_view rule = g.recordRule(n);
    const std::string_view member = g.recordProperty(n);
    if (n.isHidden() || (rule.empty() && member.empty())) continue;
    got += '[' + std::string(cst.text(id)) + '|' + std::string(rule) + '|' +
           std::string(member) + ']';
  }
  same_text(text, got, want);
}

void a_word_spells_its_flag_in_any_form() {
  CHECK(parser().getGrammar().spellingDoc("TRUE") == "Enables the feature.");
  for (const std::string form : {"doc:", "rule:", "inline:"})
    built(form + " a = TRUE; b = false; c = True; d = fAlSe; e = Truex;",
          "clean a=true b=false c=true d=false e=Truex ", value_of);
}

// `s` is spelled by both alternatives and the first one wins; `S` only by the
// second. A word no alternative spells is no token.
void the_first_alternative_that_spells_a_word_wins() {
  built("size: a : s; b : S; c : small; d : large; e : LARGE;",
        "clean a=small b=large c=small d=large e=large ", value_of);
  rejects(parser(), "size: a : Small;");
  rejects(parser(), "size: a : medium;");
}

// The same carets, where a boolean can stand and elsewhere.
void a_caret_is_offered_the_words_of_each_alternative() {
  using Features = std::vector<std::string>;
  for (const char* form : {"doc:", "rule:", "inline:"})
    CHECK(features(parser(), form, "a = ", 4) ==
          Features{"FALSE:flag", "ID:other", "TRUE:flag"});
  for (const char* body : {"a ~ ", "a ! "})
    CHECK(features(parser(), "flag:", body, 4) ==
          Features{"FALSE:flag", "TRUE:flag"});
  CHECK(features(parser(), "flag:", "a ? ", 4) ==
        Features{"NO:flag", "YES:flag"});
  same_carets("a = TRUE; b = false; c = d;");
}

// A misspelled word gives the constant of the word it is read as, in every
// form.
void a_misspelled_word_gives_its_constant() {
  built(
      "flag: a ! TRUR; b ! fAlSr; c ~ TRUR; d ~ fAlSr; e * TRUR; f * fAlSr; "
      "g ? YAS;",
      "a=true b=false c=true d=false e=true f=false g=true ", flag_of);
}

// A dropped token beside the value takes nothing from what the rule passes,
// nor do bytes no alphabet reads.
void a_dropped_token_leaves_the_value() {
  built("gated: a = TRUE; b = OFF;", "clean a=true b=false ", flag_of);
  built("gated: a = @ TRUE; b = @ OFF; c = @ FALSE; d = @ ON;",
        "a=true b=false c=false d=true ", flag_of);
  built("gatedinline: a = ^ 3; b = ^ -4;", "a=3 b=-4 ", count_of);
  built("faced: a faced;", "clean a=23 ", count_of);
}

// One record a word, naming the rule written there, if any.
void a_word_has_one_record() {
  records("doc: a = TRUE;",
          "[a|ID|name][TRUE|DocumentedBool|flag][a = TRUE;||items]");
  records("rule: a = TRUE;", "[a|ID|name][TRUE|Bool|flag][a = TRUE;||items]");
  records("inline: a = TRUE;", "[a|ID|name][TRUE||flag][a = TRUE;||items]");
  records("flag: a ! TRUE; c ? no;",
          "[a|ID|name][TRUE|Bool|flag][a ! TRUE;||items][c|ID|name][no||flag]"
          "[c ? no;||items]");
  records("count: c % ( abc ); d # x y;",
          "[c|ID|name][abc|ID|][( abc )|Measure|count][c % ( abc );||items]"
          "[d|ID|name][x|ID|][y|ID|][x y||count][d # x y;||items]");
}

// `as` converts the text or the parts of what it reads, a data rule's
// alternative as a member's payload.
void a_conversion_reads_a_text_or_its_parts() {
  built("count: a # x y z; b # 42; c % ( abc ); d % [ p q ]; e % [ ];",
        "clean a=3 b=42 c=5 d=4 e=2 ", count_of);
  built("count: a # ; b # 4x2; c % ( abc ; d % [ p q ;", "a=0 b=4 c=0 d=0 ",
        count_of);
  // A value that only looks like a conversion result is the value itself.
  built("count: a @ x y z;", "clean a=3 ", reading_of);
  built("count: c % ( abc ] ; d % [ p q ) ; e # x 1 y ; f % ( g h ) ;",
        "c=0 d=0 e=2 f=3 ", count_of);
}

// The record a left recursion hands over keeps its place once the test before
// it is gone.
void a_left_recursion_keeps_its_record() {
  const auto r = read_clean(parser(), "link: do a.b !");
  const auto* const in = r.valueAs<ast::Items>();
  const ast::Link* const link =
      in != nullptr && in->items.size() == 1 ? in->items[0]->link : nullptr;
  CHECK(link != nullptr && link->op == "." && link->left != nullptr &&
        link->left->name == "a" && link->right != nullptr &&
        link->right->name == "b");
}

// A word the state's joined alternatives read otherwise is read as the stack
// expects it, whatever stands before the mark.
void a_word_is_read_as_its_stack_expects() {
  built("mark: (12if [12zz <12ab {12gh #12be",
        "clean if= =zz ab= gh= be= ", other_of);
  built("mark: [12if [12be <122be {12be", "clean =if =be be= be= ", other_of);
  built("mark: #12 be[12 be <12 be (122 if {12 be",
        "clean be= =be be= if= be= ", other_of);
  built("once: (1a1c [1b1a", "clean =c =a ", other_of);
  CHECK(
      !parser().parse("once: (1a1a1c", cursiv::kNoCancel).diagnostics.empty());
}

void a_condition_answers_for_the_words_that_may_follow() {
  built("asked: (=bebe (=ace", "clean =bebe =ace ", other_of);
  CHECK(
      !parser().parse("asked: [=bebe", cursiv::kNoCancel).diagnostics.empty());
  built("barred: (=ab [=abc (=bc ab", "clean =ab =abc =ab ", other_of);
  CHECK(!parser()
             .parse("barred: (=abc ab", cursiv::kNoCancel)
             .diagnostics.empty());
  built("parts: ab( cd( ax", "clean =b = =x ", other_of);
}

void readings_that_share_a_stack_answer_apart() {
  built("shared: (abc a abc a; (abc abc a a;", "clean =abcaabca =abcabcaa ",
        other_of);
  // However many such words follow each other, the stacks stay few.
  std::string text = "shared: (", words;
  for (unsigned i = 0; i < 8; ++i) {
    text += "abc abc a a abc abc ";
    words += "abcabcaaabcabc";
  }
  built(text + "a a;", "clean =" + words + "aa ", other_of);
  built("apart: ((a a b b)", "clean =(aabb ", other_of);
  CHECK(!parser()
             .parse("apart: ((a a b b ()", cursiv::kNoCancel)
             .diagnostics.empty());
}

void a_word_past_a_condition_is_chosen_like_any_other() {
  built("past: ([aa a)([a b a)", "clean =([aa =([ab ", other_of);
  CHECK(!parser()
             .parse("past: ([aa a b)", cursiv::kNoCancel)
             .diagnostics.empty());
  built("nest: ((a aa ab(((a aa aa ab", "clean =(aaa =((aaaaa ", other_of);
  built("back: (b c babc)", "clean =bcbabc ", other_of);
}

void a_word_is_never_read_as_two_others() {
  built("cut: (a bc abc)(abc ab)", "clean =abcabc =abcab ", other_of);
  CHECK(!parser()
             .parse("cut: (a bc abc ab)", cursiv::kNoCancel)
             .diagnostics.empty());
}

// A word that starts a line follows the `;` implied before it, and is not read
// as another one.
void a_word_follows_an_implied_token() {
  built("ended: a\ndo b;c(d)\ne", "clean =a =b =c =e ", [](const ast::Item& i) {
    return i.link == nullptr ? "" : std::string(i.link->name);
  });
  built("two: (a b)[a b][a;b c]", "clean = =b =c ", other_of);
  built("stop: x be", "clean = ", other_of);
  built("stop: x a be", "clean =a ", other_of);
  built("stop: [x be be", "clean =be ", other_of);
  built("tail: (bccc)", "clean =bccc ", other_of);
  built("late: <\nbe <;be <\na", "clean =linked =linked =linked ",
        [](const ast::Item& i) {
          return std::string(i.link == nullptr ? "alone" : "linked");
        });
  for (const auto* const text : {"stop: x be be", "stop: [x be"})
    CHECK(!parser().parse(text, cursiv::kNoCancel).diagnostics.empty());
}

// The two sides of each link of a sum, `x` for a word.
std::string sides(const ast::Link* link) {
  if (link == nullptr) return "";
  if (link->left == nullptr && link->right == nullptr) return "x";
  return "(" + sides(link->left) + "|" + sides(link->right) + ")";
}

void a_sum_is_built_alike_whatever_its_words() {
  for (const std::string_view text :
       {"sum: @ + a - a ,", "sum: @ + a - c ,", "sum: @ + b - c ,"}) {
    const auto r = read_clean(parser(), text);
    const auto* const in = r.valueAs<ast::Items>();
    same_text(text, in == nullptr ? "" : sides(in->items[0]->link),
              "(|((|(x|))|x))");
  }
}

}  // namespace

void run() {
  a_word_spells_its_flag_in_any_form();
  the_first_alternative_that_spells_a_word_wins();
  a_caret_is_offered_the_words_of_each_alternative();
  a_misspelled_word_gives_its_constant();
  a_dropped_token_leaves_the_value();
  a_word_has_one_record();
  a_conversion_reads_a_text_or_its_parts();
  a_left_recursion_keeps_its_record();
  a_word_is_read_as_its_stack_expects();
  a_condition_answers_for_the_words_that_may_follow();
  readings_that_share_a_stack_answer_apart();
  a_word_past_a_condition_is_chosen_like_any_other();
  a_word_is_never_read_as_two_others();
  a_word_follows_an_implied_token();
  a_sum_is_built_alike_whatever_its_words();
}

}  // namespace branch_values_cases
