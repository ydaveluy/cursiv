// Two entries over one rule set: each closure is a lane of its own.

#include <memory>

#include "cursiv/Check.hpp"
#include "cursiv/FuzzLane.hpp"
#include "requirements/RequirementsGrammar.hpp"
#include "requirements/generated/Requirements/Module.hpp"
#include "requirements/generated/Tests/Module.hpp"

namespace {
void fuzz_requirements() {
  namespace g = req::generated::Requirements;
  const std::unique_ptr<cursiv::Parser> parser = g::createParser();
  const std::unique_ptr<cursiv::AstReflection> reflection =
      g::createAstReflection();
  CHECK(cursiv::fuzzer::lane<req::Requirements>("requirements", *parser,
                                                *reflection, 400, 0x5eed0c)
        == 0);
}
void fuzz_reqtests() {
  namespace g = req::generated::Tests;
  const std::unique_ptr<cursiv::Parser> parser = g::createParser();
  const std::unique_ptr<cursiv::AstReflection> reflection =
      g::createAstReflection();
  CHECK(cursiv::fuzzer::lane<req::Tests>("reqtests", *parser, *reflection, 400,
                                         0x5eed0d)
        == 0);
}
}  // namespace

int main() {
  fuzz_requirements();
  fuzz_reqtests();
  return cursiv::test::report("requirements_fuzz_test");
}
