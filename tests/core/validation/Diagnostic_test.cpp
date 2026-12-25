// The integer half of `DiagnosticCode`, LSP's `integer | string`.

#include "cursiv/validation/Diagnostic.hpp"

#include <cstdint>
#include <string_view>

#include "cursiv/Check.hpp"
namespace {

void an_integer_code_holds_only_that_alternative() {
  const cursiv::DiagnosticCode code(std::int64_t{42});
  CHECK(code.isInteger());
  CHECK(!code.isString());
  CHECK(code.integer() == 42);
}

void an_integer_code_compares_both_ways() {
  const cursiv::DiagnosticCode code(std::int64_t{7});
  CHECK(code == std::int64_t{7});
  CHECK(!(code == std::int64_t{8}));
  CHECK(!(code == "7"));  // a string code names a different alternative

  const cursiv::DiagnosticCode same(std::int64_t{7});
  const cursiv::DiagnosticCode other("7");
  CHECK(code == same);
  CHECK(!(code == other));
}

}  // namespace

int main() {
  an_integer_code_holds_only_that_alternative();
  an_integer_code_compares_both_ways();
  return cursiv::test::report("Diagnostic_test");
}
