#include "cursiv/Version.hpp"

#include "cursiv/Check.hpp"

// The version is three numbers a language can test at preprocessing.
static_assert(CURSIV_VERSION_MAJOR * 10000 + CURSIV_VERSION_MINOR * 100 +
                  CURSIV_VERSION_PATCH >=
              200);

int main() { return cursiv::test::report("Version_test"); }
