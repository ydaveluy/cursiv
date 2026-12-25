// The pure infix form: the precedence levels and their parentheses.

#include <memory>

#include "arithmetics/ArithmeticsGrammar.hpp"
#include "arithmetics/generated/Arith/Module.hpp"
#include "cursiv/Check.hpp"
#include "cursiv/FuzzLane.hpp"

namespace {
void fuzz_arithmetics() {
  namespace g = arith::generated::Arith;
  const std::unique_ptr<cursiv::Parser> parser = g::createParser();
  const std::unique_ptr<cursiv::AstReflection> reflection =
      g::createAstReflection();
  CHECK(cursiv::fuzzer::lane<arith::Arith>("arithmetics", *parser, *reflection,
                                           400, 0x5eed09)
        == 0);
}
}  // namespace

int main() {
  fuzz_arithmetics();
  return cursiv::test::report("arithmetics_fuzz_test");
}
