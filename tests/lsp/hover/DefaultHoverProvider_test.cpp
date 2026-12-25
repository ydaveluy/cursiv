#include <memory>
#include <optional>
#include <source_location>
#include <string>
#include <string_view>
#include <utility>

#include "cursiv/Check.hpp"
#include "cursiv/ExpectFunction.hpp"
#include "cursiv/ExpectedHover.hpp"
#include "cursiv/ExpectedSymbols.hpp"
#include "cursiv/ExpectedWorkspaceSymbols.hpp"
#include "cursiv/RangeUtils.hpp"
#include "cursiv/TestWorkspace.hpp"
#include "cursiv/hover/HoverProvider.hpp"
#include "cursiv/parser/Parser.hpp"
#include "cursiv/protocol/Types.hpp"
#include "cursiv/services/LspServices.hpp"
#include "cursiv/syntax-tree/AstReflection.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "duallr/generated/D2/Module.hpp"
#include "support/ModuleWorld.hpp"
#include "support/UnplacedNames.hpp"
#include "support/WorkspaceWorld.hpp"

namespace lsp = cursiv::lsp;

namespace {

namespace ct = cursiv::test;

// The workspace language: its keywords carry `.doc<>()` and its members hold
// references.
using World = support::LspWorkspace;

// The hover at `<|at>` reads `prose` and ranges over `word`.
void expect_word_hover(
    std::string_view text, std::string_view prose,
    const std::source_location& at = std::source_location::current()) {
  const World world;
  ct::TestWorkspace fixture(world.shared);
  fixture.parse({{"file:///w/a.ws", text}}, cursiv::kNoCancel);
  const auto& file = fixture.at("file:///w/a.ws");
  const auto hover = world.ws->hoverProvider->getHoverContent(
      *file.document, file.lspRange("at").start, cursiv::kNoCancel);
  CHECK(hover.has_value() && hover->range.has_value());
  if (!hover.has_value() || !hover->range.has_value()) return;
  ct::expectedFunction(std::get<lsp::MarkupContent>(hover->contents).value,
                       prose, "hover", at);
  ct::expectedFunction(ct::rangeToString(*hover->range),
                       ct::rangeToString(file.lspRange("word")), "range", at);
}

// The range is the keyword alone, not the declaration it starts.
void a_documented_keyword_answers_the_grammars_prose() {
  expect_word_hover(
      "datatype String\n"
      "<|word:e<|at>ntity|> E { f : String }\n",
      "Declares an entity, closed by `}`.");
}

// A word with a text per use answers with the text of the use under the caret,
// even where two rules start the same or a data rule reads it alone. A word
// with one text answers it wherever it is a keyword, never on a name.
void a_word_answers_the_text_of_its_use(
    std::unique_ptr<cursiv::Parser> parser,
    std::unique_ptr<cursiv::AstReflection> reflection) {
  support::World<cursiv::SharedLspServices> world;
  const cursiv::LspServices* const language =
      &support::add_language<cursiv::LspServices>(
          world.shared, {"dual", {".dual"}, {}}, std::move(parser),
          std::move(reflection));
  const auto expect = [&](std::string text, std::optional<std::string> hover) {
    ct::expectHover(*language,
                    {.text = std::move(text), .hover = std::move(hover)});
  };
  expect("t<|>win a!", "First twin.");
  expect("t<|>win a?", "Second twin.");
  expect("tw<|>ice a twice", "Opens.");
  expect("twice a tw<|>ice", "Closes.");
  expect("use twin h<|>igh", "High.");
  expect("st<|>ate a", "Names a state.");
  expect("twin st<|>ate!", std::nullopt);
  expect(std::string("a\0b<|>x", 7), std::nullopt);
}

// A name spelled like a documented keyword shows no keyword prose.
void a_name_spelled_like_a_keyword_is_not_one() {
  const World world;
  ct::expectHover(*world.ws, {.text = "datatype String\n"
                                      "entity Ent<|>ity { f : String }\n"});
}

// A CST span is half-open, so a caret right after a word is outside it: hover
// retries one byte back, so a double-click is on the selected word.
void a_caret_one_byte_past_the_word_is_still_on_it() {
  const World world;
  ct::expectHover(*world.ws, {.text = "datatype String\n"
                                      "entity<|> E { f : String }\n",
                              .hover = "Declares an entity, closed by `}`."});
  // A comment or a brace that follows is no word of its own.
  ct::expectHover(*world.ws, {.text = "datatype String\n"
                                      "entity<|>/* c */ E { f : String }\n",
                              .hover = "Declares an entity, closed by `}`."});
  ct::expectHover(*world.ws, {.text = "datatype String\n"
                                      "entity<|>{ f : String }\n",
                              .hover = "Declares an entity, closed by `}`."});
  ct::expectHover(*world.ws, {.text = "datatype String\n"
                                      "entity /<|>* c */ E { f : String }\n"});
}

// The range is the name as written here, not the target's.
void a_resolved_reference_answers_its_declarations_documentation() {
  expect_word_hover(
      "/** The string. */\n"
      "datatype String\n"
      "entity E { f : <|word:S<|at>tring|> }\n",
      "The string.");
}

// `nullopt`, not an empty popup: an editor draws a frame around whatever it
// gets.
void a_caret_on_nothing_answers_nothing() {
  const World world;
  ct::expectHover(*world.ws, {.text = "<|>\n\ndatatype String\n"});

  // A name with no documentation.
  ct::expectHover(*world.ws, {.text = "datatype St<|>ring\n"});
}

}  // namespace

int main() {
  cursiv::test::countExpectations();
  a_documented_keyword_answers_the_grammars_prose();
  a_word_answers_the_text_of_its_use(
      tdual::generated::D2::createParser(),
      tdual::generated::D2::createAstReflection());
  a_caret_one_byte_past_the_word_is_still_on_it();
  a_name_spelled_like_a_keyword_is_not_one();
  a_resolved_reference_answers_its_declarations_documentation();
  a_caret_on_nothing_answers_nothing();
  return cursiv::test::report("DefaultHoverProvider_test");
}
