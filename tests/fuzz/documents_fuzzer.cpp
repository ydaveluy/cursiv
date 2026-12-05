// libFuzzer over the documents a grammar writes: the input takes every
// decision of the walk, and the parser's tree is weighed against the grammar's.

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>

#include "cursiv/FuzzRun.hpp"
#include CURSIV_FUZZ_GRAMMAR_HEADER
#include CURSIV_FUZZ_MODULE_HEADER

namespace fd = cursiv::fuzzer::detail;

namespace {

// The input read as decisions, a byte or more each. Once it runs out, the walk
// closes on the shortest derivation.
struct ByteSource final : fd::DecisionSource {
  ByteSource(const std::uint8_t* data, std::size_t size)
      : _next(data), _end(data + size) {}

  unsigned choose(fd::DecisionKind, unsigned n) override {
    unsigned value = 0;
    for (unsigned left = n - 1; left != 0; left >>= 8)
      value = value << 8 | (_next != _end ? *_next++ : 0u);
    return value % n;
  }
  [[nodiscard]] bool exhausted() const override { return _next == _end; }

 private:
  const std::uint8_t* _next;
  const std::uint8_t* _end;
};

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data,
                                      std::size_t size) {
  using G = CURSIV_FUZZ_GRAMMAR;
  static const auto parser = CURSIV_FUZZ_MODULE::createParser();
  static const auto reflection = CURSIV_FUZZ_MODULE::createAstReflection();
  static const fd::GrammarCost cost(fd::kDeclaredModel<G>, fd::kActions<G>);
  static const fd::GrammarGenerator gen{fd::kDeclaredModel<G>, fd::kLexicon<G>,
                                        fd::kActions<G>, cost, 256};
  ByteSource src(data, size);
  fd::Lane lane;
  if (!fd::judge(CURSIV_FUZZ_NAME, 0, gen, src, *parser, *reflection, lane)) {
    std::fflush(stdout);
    std::abort();
  }
  return 0;
}
