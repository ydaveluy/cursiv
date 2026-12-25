// Cross references and entity inheritance.

#include <memory>

#include "cursiv/Check.hpp"
#include "cursiv/FuzzLane.hpp"
#include "domainmodel/DomainModelGrammar.hpp"
#include "domainmodel/generated/DomainModel/Module.hpp"

namespace {
void fuzz_domainmodel() {
  namespace g = dm::generated::DomainModel;
  const std::unique_ptr<cursiv::Parser> parser = g::createParser();
  const std::unique_ptr<cursiv::AstReflection> reflection =
      g::createAstReflection();
  CHECK(cursiv::fuzzer::lane<dm::DomainModel>("domainmodel", *parser,
                                              *reflection, 400, 0x5eed06)
        == 0);
}
}  // namespace

int main() {
  fuzz_domainmodel();
  return cursiv::test::report("domainmodel_fuzz_test");
}
