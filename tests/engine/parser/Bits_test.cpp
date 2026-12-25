
#include "cursiv/engine/parser/Bits.hpp"

#include "cursiv/Check.hpp"

namespace {

using namespace cursiv::engine::gen;

void barring_a_terminal_preserves_the_kernel_origins() {
  Bits lookahead(129), barred(65);
  lookahead.set(64);
  lookahead.set(128);
  barred.set(64);
  lookahead.remove(barred);
  CHECK(!lookahead.test(64) && lookahead.test(128));
}

}  // namespace

int main() {
  barring_a_terminal_preserves_the_kernel_origins();
  return cursiv::test::report("Bits_test");
}
