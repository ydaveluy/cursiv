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
#include "cursiv/syntax-tree/AstBuildError.hpp"
#include "cursiv/syntax-tree/ParseResult.hpp"
#include "engines/shared/BranchValuesGrammar.hpp"

namespace branch_values_cases {

// One boolean three ways, as documented, plain and inline alternatives: the
// same tree, the same records but for the rule, the same words at the carets.

namespace {

using namespace tbranch;

const cursiv::Parser& parser() {
  static const auto instance = tbranch::generated::Suite::createParser();
  return *instance;
}

bool clean(const cursiv::ParseResult& r) {
  return r.accepted && r.diagnostics.empty() &&
         r.error == cursiv::AstBuildError::None && r.value != nullptr;
}

// Each item as `name=value`, the value being the flag, the size or the name.
std::string items(const cursiv::ParseResult& r) {
  const auto* in = r.valueAs<ast::Items>();
  if (!clean(r) || in == nullptr) return "refused";
  std::string out;
  for (const ast::Item* i : in->items) {
    out += std::string(i->name) + '=';
    if (!i->other.empty())
      out += i->other;
    else if (i->size != ast::Size::none)
      out += i->size == ast::Size::small ? "small" : "large";
    else
      out += i->flag ? "true" : "false";
    out += ' ';
  }
  return out;
}

// Each item as `name=value`, `show` giving the value, whether or not the
// parse repaired the text: `clean ` leads a document read as written.
template <class Show>
void built(std::string_view text, std::string_view want, Show show) {
  const std::string source(text);
  const cursiv::ParseResult r = parser().parse(source, cursiv::kNoCancel);
  const auto* in = r.valueAs<ast::Items>();
  std::string got = r.diagnostics.empty() ? "clean " : "";
  if (in != nullptr)
    for (const ast::Item* i : in->items)
      got += std::string(i->name) + '=' + show(*i) + ' ';
  if (got != want)
    std::printf("[%s]: got [%s], wanted [%s]\n", source.c_str(), got.c_str(),
                std::string(want).c_str());
  CHECK(got == want);
}
std::string flag_of(const ast::Item& i) { return i.flag ? "true" : "false"; }
std::string count_of(const ast::Item& i) { return std::to_string(i.count); }
std::string reading_of(const ast::Item& i) {
  return i.reading.value ? std::to_string(*i.reading.value) : "none";
}

void values(std::string_view text, std::string_view want) {
  const std::string source(text);
  const std::string got = items(parser().parse(source, cursiv::kNoCancel));
  if (got != want)
    std::printf("[%s]: got [%s], wanted [%s]\n", source.c_str(), got.c_str(),
                std::string(want).c_str());
  CHECK(got == want);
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
  const std::string source(text);
  const cursiv::ParseResult r = parser().parse(source, cursiv::kNoCancel);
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
  if (got != want) std::printf("[%s]: got [%s]\n", source.c_str(), got.c_str());
  CHECK(got == want);
}

}  // namespace

void run() {
  CHECK(parser().getGrammar().spellingDoc("TRUE") == "Enables the feature.");
  for (const char* form : {"doc:", "rule:", "inline:"})
    values(std::string(form) +
               " a = TRUE; b = false; c = True; d = fAlSe; e = Truex;",
           "a=true b=false c=true d=false e=Truex ");

  // `s` is spelled by both alternatives and the first one wins; `S` only by
  // the second. A word no alternative spells is no token.
  values("size: a : s; b : S; c : small; d : large; e : LARGE;",
         "a=small b=large c=small d=large e=large ");
  values("size: a : Small;", "refused");
  values("size: a : medium;", "refused");

  // The same carets, where a boolean can stand and elsewhere.
  for (const char* form : {"doc:", "rule:", "inline:"})
    CHECK(features(parser(), form, "a = ", 4) ==
          std::vector<std::string>{"FALSE:flag", "ID:other", "TRUE:flag"});
  CHECK(features(parser(), "flag:", "a ~ ", 4) ==
        std::vector<std::string>{"FALSE:flag", "TRUE:flag"});
  CHECK(features(parser(), "flag:", "a ! ", 4) ==
        std::vector<std::string>{"FALSE:flag", "TRUE:flag"});
  CHECK(features(parser(), "flag:", "a ? ", 4) ==
        std::vector<std::string>{"NO:flag", "YES:flag"});
  same_carets("a = TRUE; b = false; c = d;");

  // A misspelled word gives the constant of the word it is read as, in every
  // form.
  built(
      "flag: a ! TRUR; b ! fAlSr; c ~ TRUR; d ~ fAlSr; e * TRUR; f * fAlSr; "
      "g ? YAS;",
      "a=true b=false c=true d=false e=true f=false g=true ", flag_of);

  // A dropped token beside the value takes nothing from what the rule passes.
  built("gated: a = TRUE; b = OFF;", "clean a=true b=false ", flag_of);
  built("gated: a = @ TRUE; b = @ OFF; c = @ FALSE; d = @ ON;",
        "a=true b=false c=false d=true ", flag_of);
  // So do bytes no alphabet reads, in front of a value that takes no rule.
  built("gatedinline: a = ^ 3; b = ^ -4;", "a=3 b=-4 ", count_of);
  built("faced: a faced;", "clean a=23 ", count_of);

  // One record a word, naming the rule written there, if any.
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

  // `as` converts the text or the parts of what it reads, a data rule's
  // alternative as a member's payload.
  built("count: a # x y z; b # 42; c % ( abc ); d % [ p q ]; e % [ ];",
        "clean a=3 b=42 c=5 d=4 e=2 ", count_of);
  built("count: a # ; b # 4x2; c % ( abc ; d % [ p q ;", "a=0 b=4 c=0 d=0 ",
        count_of);
  // A value that only looks like a conversion result is the value itself.
  built("count: a @ x y z;", "clean a=3 ", reading_of);
  built("count: c % ( abc ] ; d % [ p q ) ; e # x 1 y ; f % ( g h ) ;",
        "c=0 d=0 e=2 f=3 ", count_of);

  // The record a left recursion hands over keeps its place once the test
  // before it is gone.
  const std::string chained = "link: do a.b !";
  const cursiv::ParseResult r = parser().parse(chained, cursiv::kNoCancel);
  const auto* in = r.valueAs<ast::Items>();
  const ast::Link* link = clean(r) && in != nullptr && in->items.size() == 1
                              ? in->items[0]->link
                              : nullptr;
  CHECK(link != nullptr && link->op == "." && link->left != nullptr &&
        link->left->name == "a" && link->right != nullptr &&
        link->right->name == "b");
}

}  // namespace branch_values_cases
