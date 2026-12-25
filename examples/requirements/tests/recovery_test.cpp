#include <algorithm>
#include <memory>
#include <string>
#include <string_view>

#include "cursiv/Check.hpp"
#include "cursiv/RecoveryLane.hpp"
#include "cursiv/parser/Parser.hpp"
#include "requirements/generated/Requirements/Module.hpp"

namespace {
using namespace cursiv::test;

// A quote too many inside a text costs none of the keywords around it.
void an_extra_quote_keeps_the_keywords(const cursiv::Parser& parser) {
  const auto seed =
      readFile(std::string(CURSIV_RECOVERY_CORPUS) + "/valid.req");
  const auto before = repairedText(parser, seed);
  auto broken = seed;
  const auto at = broken.find("A test identifier");
  CHECK(at != std::string::npos);
  if (at != std::string::npos) {
    broken.insert(at + 8, 1, '"');
    const auto after = repairedText(parser, broken);
    CHECK(after.accepted && after.recovered);
    for (const std::string token : {"req", "applicable", "for"})
      CHECK(std::count(after.tokens.begin(), after.tokens.end(), token)
            == std::count(before.tokens.begin(), before.tokens.end(), token));
  }
}
}  // namespace

int main(int argc, char** argv) {
  countExpectations();
  const std::unique_ptr<cursiv::Parser> parser =
      req::generated::Requirements::createParser();
  an_extra_quote_keeps_the_keywords(*parser);
  expectRepairs(*parser, CURSIV_RECOVERY_CORPUS, "valid.req",
                argc > 1 && std::string_view(argv[1]) == "--write");
  return report("requirements_recovery_test");
}
