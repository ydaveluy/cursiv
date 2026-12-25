// Parses the sample document and checks its AST. Update the checks at the end
// when you change the language.

#include <string>

#include "cursiv/Check.hpp"
#include "cursiv/ParseHelper.hpp"
#include "cursiv/services/CoreLanguage.hpp"
#include "@CURSIV_NEW_ID@/CoreServices.hpp"
#include "@CURSIV_NEW_ID@/ast.hpp"

namespace {

void the_sample_parses() {
  // Create the language services, including the parser.
  const auto language = cursiv::createLanguage<
      @CURSIV_NEW_ID@::@CURSIV_NEW_CLASS@CoreServices,
      @CURSIV_NEW_ID@::@CURSIV_NEW_CLASS@SharedCoreServices,
      @CURSIV_NEW_ID@::install_core_module>();

  const std::string text = cursiv::test::readFile(CURSIV_SAMPLE);
  CHECK(!text.empty());
  const cursiv::ParseResult result =
      cursiv::test::expectCleanParse(*language.language.parser, text);

  const auto* const model = result.valueAs<@CURSIV_NEW_ID@::ast::Model>();
  REQUIRE(model != nullptr);
  CHECK(model->persons.size() == 2);
  CHECK(model->greetings.size() == 2);
}

}  // namespace

int main() {
  cursiv::test::countExpectations();
  the_sample_parses();
  return cursiv::test::report("@CURSIV_NEW_ID@_grammar_test");
}
