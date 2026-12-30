
#include "cursiv/ValidationHelper.hpp"

#include <string>

#include "cursiv/Check.hpp"
#include "cursiv/ExpectDiagnosticOptions.hpp"
#include "support/ModuleWorld.hpp"
#include "support/TestHelpers.hpp"

namespace ct = cursiv::test;

namespace {

using support::kModel;
using support::passes;
using World = support::ModuleWorld;

// A clean document has nothing to say, and the parse half is a finding like
// any other -- which is what `failOnParsingErrors` refuses.
void a_clean_document_answers_no_issue() {
  World world;
  const ct::ValidationResult clean =
      ct::validationHelper(world.language, std::string(kModel));
  CHECK(passes([&] { ct::expectNoIssues(clean); }));

  ct::ValidationHelperOptions strict{.failOnParsingErrors = true};
  CHECK(passes([&] {
    (void)ct::validationHelper(world.language, std::string(kModel), strict);
  }));
  CHECK(!passes([&] {
    (void)ct::validationHelper(world.language, "entity A { x  String }\n",
                               strict);
  }));
  strict.parseOptions.build.validation = false;
  CHECK(!passes([&] {
    (void)ct::validationHelper(world.language, "entity A { x  String }\n",
                               strict);
  }));
}

}  // namespace

int main() {
  a_clean_document_answers_no_issue();
  return cursiv::test::report("ValidationHelper_test");
}
