#include "cursiv/grammar/Grammar.hpp"

#include <algorithm>
#include <cstdio>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

#include "core/syntax-tree/DualGrammar.hpp"
#include "cursiv/Check.hpp"
#include "cursiv/engine/generator/TextMate.hpp"
#include "cursiv/engine/grammar/Lower.hpp"
#include "cursiv/engine/grammar/View.hpp"
#include "cursiv/grammar/GrammarSpec.hpp"
#include "cursiv/grammar/expr.hpp"
#include "cursiv/parser/Parser.hpp"
#include "cursiv/syntax-tree/Cst.hpp"
#include "cursiv/syntax-tree/ParseResult.hpp"
#include "cursiv/utils/ctstring.hpp"
#include "docswide/generated/G/Module.hpp"
#include "duallr/generated/D2/Module.hpp"

// The one `Grammar` over the generated metadata: a documented word answers its
// prose from any spelling it matches, and only from those.
namespace default_grammar {

namespace {

void expect(bool ok, const char* what) {
  if (!ok) {
    std::printf("FAIL %s\n", what);
    ++cursiv::test::failures;
  }
}

// The text the tree holds over the `nth` leaf spelling `word`.
std::string_view use_doc(const cursiv::Parser& parser, std::string_view text,
                         std::string_view word, unsigned nth = 0) {
  const cursiv::ParseResult read = parser.parse(text, cursiv::kNoCancel);
  const cursiv::Cst& cst = read.cst();
  for (cursiv::NodeId id = 0; id < cst.size(); ++id)
    if (cst[id].subtreeSize == 1 && cst.text(id) == word && nth-- == 0)
      return parser.getGrammar().recordDoc(cst[id]);
  return {};
}

void words_with_a_text_per_use(const cursiv::Parser& parser) {
  const auto is = [&](std::string_view text, std::string_view word,
                      std::string_view doc, const char* what,
                      unsigned nth = 0) {
    expect(use_doc(parser, text, word, nth) == doc, what);
  };
  is("twin a!", "twin", "First twin.", "a rule's own text, the start shared");
  is("twin a?", "twin", "Second twin.", "the other rule's own text");
  is("twice a twice", "twice", "Opens.", "a first use in one rule");
  is("twice a twice", "twice", "Closes.", "a second use in one rule", 1);
  is("use twin high", "twin", "", "a use with no text");
  is("use twin high", "high", "High.", "an arm of a data rule");
  is("use twin low", "low", "Low.", "the other arm");
  is("use twin named", "named", "Named.", "a use that writes a member");
  is("use twin opt high", "opt", std::string_view("May\0be.", 7),
     "an optional use");
  is("use twin rep rep high", "rep", "Again.", "a repeated use", 1);
  is("other opt rep high low named", "opt", "Perhaps.", "another optional use");
  is("other opt rep high low named", "rep", "Once more.", "another use");
  is("other opt rep high low named", "high", "Tall.", "a use in a sequence");
  is("use twin HiGh", "HiGh", "High.",
     "a folded word keeps the data rule's meaning");
  is("other enable high low named", "enable", "Allows this declaration.",
     "an exact use beside a folded terminal");
  is("other HiGh low named", "HiGh", "Tall.",
     "the same spelling keeps the other rule's meaning");
  is("other opt rep high low named", "named", "Called.", "another member use");
  is("ahead rep rep a", "rep", "Ahead.", "a use a condition reads first");
  is("ahead rep rep a", "rep", "Ahead.",
     "its next turn, which the condition read too", 1);
  is("state x", "state", "", "a word with one text is left to its spelling");
  const cursiv::Grammar& g = parser.getGrammar();
  expect(g.spellingDoc("enable").empty(),
         "the exact spelling matches both documented meanings");
  expect(g.spellingDoc("HiGh").empty(),
         "a folded spelling with two meanings has no shared text");
  expect(g.spellingDoc("twin").empty(),
         "a word with several texts has none of its own");
  const cursiv::ParseResult low =
      parser.parse("use twin low", cursiv::kNoCancel);
  const auto* const word = low.valueAs<tdual::Word>();
  expect(word != nullptr && word->name == "low",
         "a data rule's value keeps its text");
  const cursiv::ParseResult named =
      parser.parse("use twin named", cursiv::kNoCancel);
  const auto* const member = named.valueAs<tdual::Word>();
  expect(member != nullptr && member->name == "named",
         "a write keeps its value");
}

void documented_words(const cursiv::Grammar& g) {
  expect(g.spellingDoc("events") == "Opens the events.", "events");
  expect(g.spellingDoc("EvEnTs") == "Opens the events.",
         "a folded word answers any case it matches");
  expect(g.spellingDoc("state") == "Names a state.", "state");
  expect(g.spellingDoc("STATE").empty(),
         "an exact word answers its own spelling alone");
  expect(g.spellingDoc("x").empty(), "a name spells no word");
  expect(g.spellingFolds("ENABLE") && g.spellingDoc("EnAbLe") == "Turns it on.",
         "a folded alternative keeps its own documentation");
  expect(!g.spellingFolds("off") && g.spellingDoc("off") == "Turns it off." &&
             g.spellingDoc("OFF").empty(),
         "a case-sensitive alternative answers only its spelling");
  expect(g.spellingDoc("signal").empty(),
         "several texts for the same alternative stay ambiguous");
  expect(g.spellingDoc(std::string_view("a\0b", 3)) ==
             std::string_view("binary\0literal", 14),
         "a spelling and its documentation keep embedded NULs");
}

// A word converts to the enumerator it names, in the case the grammar reads.
void words_name_enumerators(const cursiv::Parser& parser) {
  expect(parser.parse("EVENTS x", cursiv::kNoCancel).accepted,
         "the folded word parses");
  const auto exact = parser.parse("off x", cursiv::kNoCancel);
  const auto* const off = exact.valueAs<tdual::Word>();
  expect(off && off->mode == tdual::Mode::off && exact.diagnostics.empty(),
         "the exact alternative converts with its declared case");
  for (const auto& [text, mode] :
       {std::pair{"mode SIGNAL x", tdual::Mode::signal},
        std::pair{"mode Slow x", tdual::Mode::slow},
        std::pair{"marked SLOW x", tdual::Mode::slow}}) {
    const auto read = parser.parse(text, cursiv::kNoCancel);
    const auto* const moded = read.valueAs<tdual::Word>();
    expect(read.diagnostics.empty() && moded && moded->mode == mode,
           "a token of folded words names an enumerator in any case");
  }
  for (const auto* const text : {"SLOW x", "ENABLE x"}) {
    const auto mismatch = parser.parse(text, cursiv::kNoCancel);
    expect(mismatch.accepted && !mismatch.diagnostics.empty(),
           "a token with an exact word names an enumerator in its own case");
  }
}

// The words a grammar highlights, and the pattern put in its TextMate file.
void textmate_keywords() {
  using cursiv::engine::gen::textmate_keyword_match;
  using cursiv::engine::gen::with_keyword_match;
  expect(
      textmate_keyword_match({{"東京"}, {"β"}, {"+"}}, {.scalars = "a-z$"}) ==
          R"((?<![$a-z])(東京|β))",
      "TextMate includes keywords written with Unicode letters");
  expect(textmate_keyword_match({{"if", true}}, {.scalars = R"(&\[\])"}) ==
             R"((?<![\&\[\]])([iI][fF]))",
         "TextMate escapes metacharacters in word boundaries");
  expect(textmate_keyword_match({{"end"}, {"end!"}}, {.scalars = "a-z"}) ==
             R"((?<![a-z])(end!|end(?![a-z])))",
         "only a word ending in the word class checks its right boundary");
  expect(textmate_keyword_match({{"ss", true}, {"Σ", true}}, {}) ==
             "([sS][sS]|[Σσς])",
         "TextMate captures a folded word using the lexer's scalar cases");
  expect(textmate_keyword_match({{"K", true}, {"k!"}}, {}).starts_with("(k!|"),
         "TextMate matches k! before the folded Kelvin sign");
  expect(
      with_keyword_match(
          R"({"repositor\u0079":{"keywords":{"\u006datch":"old","name":"keep"}}})",
          "new") ==
          R"({"repositor\u0079":{"keywords":{"\u006datch":"new","name":"keep"}}})",
      "TextMate updates an escaped path and preserves neighbouring settings");
  for (const std::string_view broken :
       {R"({"repository":{"keywords":{"match":"old"}} "name":"x"})",
        R"({"repository":{"keywords":{"match":"old",}}})",
        R"({"repository":{"keywords":{"match":"old"}}} x)",
        R"({"repository":{"keywords":{"match" "old"}}})",
        R"({"repository":{"keywords":{"match":"old","n":tru}}})",
        "{\"name\":\"caf\xE9\",\"repository\":{\"keywords\":{\"match\":\"old\"}"
        "}}"})
    expect(!with_keyword_match(broken, "new"),
           "TextMate refuses text that is not JSON");
  expect(
      with_keyword_match(
          R"( {"a":[1,-2.5e3,true,null,{}],"repository":{"keywords":{"match":"o\"ld"}}} )",
          "new") ==
          R"( {"a":[1,-2.5e3,true,null,{}],"repository":{"keywords":{"match":"new"}}} )",
      "TextMate reads every kind of JSON value");
}

// A token the grammar spells is a literal wherever it is read, alone in a data
// rule too; a named terminal's text is not, even spelled like a keyword.
void literal_leaves(const cursiv::Parser& parser) {
  // Whether the first leaf spelling `word` is a literal; empty for none.
  const auto literal = [&](std::string_view text,
                           std::string_view word) -> std::optional<bool> {
    const cursiv::ParseResult read = parser.parse(text, cursiv::kNoCancel);
    const cursiv::Cst& cst = read.cst();
    for (cursiv::NodeId id = 0; id < cst.size(); ++id)
      if (cst[id].subtreeSize == 1 && cst.text(id) == word)
        return parser.getGrammar().recordIsLiteral(cst[id]);
    return std::nullopt;
  };
  expect(literal("twin a!", "twin") == true, "a keyword");
  expect(literal("twin a!", "!") == true, "punctuation");
  expect(literal("use twin high", "high") == true,
         "a keyword a data rule reads alone");
  expect(literal("use twin named", "named") == true,
         "a keyword that writes a member");
  expect(literal("twin a!", "a") == false, "a name");
  expect(literal("twin state!", "state") == false,
         "a name spelled like a keyword");
  expect(literal("# note\nstate a", "# note") == false, "a comment");
  const cursiv::ParseResult read = parser.parse("twin a!", cursiv::kNoCancel);
  expect(
      !parser.getGrammar().recordIsLiteral(read.cst()[read.cst().entryRoot()]),
      "a record with children");
}

struct FoldedChoices : cursiv::GrammarSpec {
  struct One : terminal<ikw<"one">> {};
  struct Either : terminal<ikw<"two"> | ikw<"three">> {};
  struct Mixed : terminal<ikw<"fold"> | kw<"Exact">> {};
  struct Punct : terminal<ikw<"word"> | lit<"!">> {};
  struct Plain : terminal<lit<"!"> | lit<"?">> {};
  struct Cycled : terminal<ikw<"loop"> | ref<Cycled>> {};
  struct Classed : terminal<ikw<"page"> + lit<" "> + cr<"a-z">> {};
  struct Scanned : terminal<through(ikw<"rem">, lit<"!">)> {};
  struct Root : rule<ref<One> | ref<Either> | ref<Mixed> | ref<Punct> |
                     ref<Plain> | ref<Cycled> | ref<Classed> | ref<Scanned>> {};
  using entry = Root;
};

// A terminal folds when it reads folded words and no exact cased text.
void terminal_fold_marks() {
  using namespace cursiv::engine;
  auto image = gen::grammar_image<gen::View<FoldedChoices>>();
  const gen::Cfg cfg = gen::lower(image, gen::kLowerDesc<FoldedChoices>);
  // Whether the leaf of terminal `name` is marked.
  const auto folds = [&](std::string_view name) {
    const auto t = std::ranges::find(cfg.terminals, name, &gen::Terminal::name);
    if (t == cfg.terminals.end()) return false;
    for (auto e = t->entry; e != gen::kNone; e = cfg.entries[e].before)
      if (cfg.rows[cfg.entries[e].action]->kind == WriteKind::fold) return true;
    return false;
  };
  expect(folds("One"), "an isolated folded word folds");
  expect(folds("Either"), "a choice of folded words folds");
  expect(!folds("Mixed"), "an exact cased alternative prevents folding");
  expect(folds("Punct"), "an uncased exact alternative preserves folding");
  expect(!folds("Plain"), "exact uncased alternatives alone do not fold");
  expect(folds("Cycled"), "folded literals reached through a cycle fold");
  expect(!folds("Classed"), "a class beside a folded word prevents folding");
  expect(!folds("Scanned"), "a scan prevents folding");
}

}  // namespace

void run() {
  const auto parser = tdual::generated::D2::createParser();
  documented_words(parser->getGrammar());
  words_name_enumerators(*parser);
  textmate_keywords();
  words_with_a_text_per_use(*parser);
  literal_leaves(*parser);
  terminal_fold_marks();
}

}  // namespace default_grammar

// Prose is not a name: nine words at 8 KiB each pass the 16 bits a table's
// names are indexed in, and every one still answers its own.
namespace wide_docs {

void check(const cursiv::Parser& parser) {
  const cursiv::Grammar& g = parser.getGrammar();
  for (unsigned k = 0; k < 9; ++k) {
    const std::string word = "k" + std::to_string(k);
    const auto doc = g.spellingDoc(word);
    CHECK(doc.size() == 8192);
    CHECK(doc.substr(0, 8) == "01234567");
  }
  CHECK(parser.parse("k0 k4 k8", cursiv::kNoCancel).accepted);
}

void run() { check(*tdocs::generated::G::createParser()); }

}  // namespace wide_docs

int main() {
  default_grammar::run();
  wide_docs::run();
  return cursiv::test::report("Grammar_test");
}
