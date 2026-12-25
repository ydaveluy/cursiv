// The two ways a literal is guarded: `kw<S>` takes the grammar's
// `word_boundary`, `lit<S, G>` applies `G` as spelled.

#include "cursiv/grammar/GrammarSpec.hpp"

#include <concepts>
#include <string>
#include <string_view>
#include <type_traits>

#include "core/grammar/SpellingGrammars.hpp"
#include "cursiv/Check.hpp"
#include "cursiv/grammar/expr.hpp"
#include "cursiv/grammar/word_final_in.hpp"
#include "cursiv/parser/Parser.hpp"
#include "cursiv/utils/ctstring.hpp"
#include "spelldashed/generated/Dashed/Module.hpp"
#include "spellplain/generated/Plain/Module.hpp"
#include "support/GrammarDump.hpp"
#include "support/World.hpp"

namespace {

using support::parses;

using namespace cursiv;

// `kw<>` carries a sentinel, not a decision: which characters bound a token
// is what a grammar declares, and none is in scope at a factory.
static_assert(std::is_same_v<std::remove_cv_t<decltype(GrammarSpec::kw<"if">)>,
                             detail::Lit<"if", false, detail::WordBound>>);
static_assert(std::is_same_v<std::remove_cv_t<decltype(GrammarSpec::kw<"[">)>,
                             detail::Lit<"[", false, detail::WordBound>>);
static_assert(std::is_same_v<std::remove_cv_t<decltype(GrammarSpec::ikw<"if">)>,
                             detail::Lit<"if", true, detail::WordBound>>);

// `lit<S>` has no guard: the node parameter stays void where none was handed.
static_assert(
    std::is_same_v<std::remove_cv_t<decltype(GrammarSpec::lit<"toto">)>,
                   detail::Lit<"toto">>);

const cursiv::Parser& spellplain() {
  return support::parser_of<&tspell::generated::Plain::createParser>();
}
const cursiv::Parser& spelldashed() {
  return support::parser_of<&tspell::generated::Dashed::createParser>();
}

// The guard exists only where the text can run into the boundary class:
// `kw<"[">` accepts `[abc` unless the grammar puts `[` in its boundary.

void the_word_final_rule() {
  // '[' is in no usual boundary, so the keyword carries no guard...
  CHECK(support::dump_compiled<tspell::Default>().find("'[' NAME") !=
        std::string::npos);
  // ...nor where the declared class is digits, which '[' is not...
  CHECK(support::dump_compiled<tspell::Digits>().find("'[' NAME") !=
        std::string::npos);
  // ...and it gains one exactly where the class, named once, admits it.
  const auto bracketed = support::dump_compiled<tspell::Bracketed>();
  CHECK(bracketed.starts_with("grammar Bracketed word [[a-z];\n"));
  CHECK(bracketed.find("\"[\" NAME") != std::string::npos);
}

void the_declared_class_decides() {
  CHECK(parses(spellplain(), "if x"));
  CHECK(parses(spelldashed(), "if x"));
  CHECK(parses(spellplain(), "if-x"));    // '-' ends the token here
  CHECK(!parses(spelldashed(), "if-x"));  // ...and does not there
  // The guard is a boundary, not a separator: `_` is a word character in both.
  CHECK(!parses(spellplain(), "if_x"));
  CHECK(!parses(spelldashed(), "if_x"));
}

// Dropping the guard that cannot fire is what keeps `kw<"(">` and `lit<"(">`
// one element row -- per grammar, the only scope in which that is true.

struct Fused : cursiv::GrammarSpec {
  struct A : rule<kw<"("> + lit<"("> + kw<"if">> {};
  using entry = A;
};
struct Kept : cursiv::GrammarSpec {
  static constexpr auto word_boundary = cr<"(a-z">;
  struct A : rule<kw<"("> + lit<"("> + kw<"if">> {};
  using entry = A;
};

void the_hub_fuses_what_cannot_fire() {
  // Two spellings of '(' that no parse can tell apart are one matcher, and
  // the dump is where the fusion shows.
  CHECK(support::dump_compiled<Fused>().find("'(' '(' \"if\"") !=
        std::string::npos);
  // ...and a boundary that admits '(' tells them apart, so the `kw` keeps its
  // guard and no fusion happens. Same three elements, two answers: the
  // boundary decides, never the spelling.
  CHECK(support::dump_compiled<Kept>().find("'(' '(' \"if\"") ==
        std::string::npos);
}

// The level table is read outside the body walk, by the climb and by the
// element table: it goes through the same resolution, or `kw<"*">` would keep
// a guard the grammar dropped and stop matching `2*3`.

void an_operator_is_resolved_too() {
  CHECK(support::dump_compiled<tspell::Calc>().find(
            "levels(left('*'), left('+'))") != std::string::npos);
}

// ...and the same from the other side: an `ikw<>` with no letter that
// has another case is the `kw<>` of its spelling, the same node.
static_assert(cursiv::detail::holds_a_letter<"if">());
static_assert(cursiv::detail::holds_a_letter<"IF">());
static_assert(!cursiv::detail::holds_a_letter<"==">());
static_assert(!cursiv::detail::holds_a_letter<"5">());
static_assert(
    std::same_as<std::remove_cvref_t<decltype(cursiv::GrammarSpec::ikw<"==">)>,
                 std::remove_cvref_t<decltype(cursiv::GrammarSpec::kw<"==">)>>);
static_assert(!std::same_as<
              std::remove_cvref_t<decltype(cursiv::GrammarSpec::ikw<"if">)>,
              std::remove_cvref_t<decltype(cursiv::GrammarSpec::kw<"if">)>>);
// A letter is any character with another case, ASCII or not.
static_assert(cursiv::detail::holds_a_letter<"ΣΟΦΊΑ">());
static_assert(!cursiv::detail::holds_a_letter<"中文">());
// Under a class not closed under case, every case of the last letter asks.
static_assert(cursiv::detail::word_final_in("ÉTÉ", 0, false, "a-zé", true));
static_assert(!cursiv::detail::word_final_in("ÉTÉ", 0, false, "a-zé", false));

}  // namespace

int main() {
  the_word_final_rule();
  the_declared_class_decides();
  the_hub_fuses_what_cannot_fire();
  an_operator_is_resolved_too();
  return cursiv::test::report("GrammarSpec_test");
}
