// libFuzzer over arbitrary text: the parser reads or repairs it, and what it
// writes must be a tree over that text.

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string_view>

#include "cursiv/CstInvariants.hpp"
#include "cursiv/syntax-tree/ParseResult.hpp"
#include CURSIV_FUZZ_MODULE_HEADER

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data,
                                      std::size_t size) {
  static const auto parser = CURSIV_FUZZ_MODULE::createParser();
  const std::string_view text(reinterpret_cast<const char*>(data), size);
  const cursiv::ParseResult r = parser->parse(text);
  const auto tape = cursiv::fuzzer::detail::CstInvariants{}.run(r.cst(), text);
  if (!tape.ok) {
    std::fprintf(stderr, "FAIL %s: %s at record %u\n", CURSIV_FUZZ_NAME,
                 tape.why.c_str(), tape.at);
    std::abort();
  }
  for (const auto& d : r.diagnostics)
    if (d.begin > d.end || d.end > text.size()) {
      std::fprintf(stderr,
                   "FAIL %s: a diagnostic's span leaves the text: %u..%u\n",
                   CURSIV_FUZZ_NAME, d.begin, d.end);
      std::abort();
    }
  return 0;
}
