// Test the generated parser. A refused grammar skips the long run's
// check and fails a regression test.
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

#include "oracle/rgram_lane.hpp"

#if __has_include(RGRAM_MODULE)
#include RGRAM_MODULE
#include "cursiv/engine/parser/LanguageParser.hpp"
#include "cursiv/engine/parser/Parse.hpp"
#include "cursiv/engine/parser/Split.hpp"
#include "cursiv/syntax-tree/CstBuilder.hpp"

namespace {

namespace g = RGRAM_NS::generated::G;

// A text one grammar is judged on beside the drawn ones.
struct Sample {
  std::string_view grammar{};
  std::string_view text{};
  // The parser reads it, with a repair or without.
  bool accepted = false;
  // Where not zero, the most steps a reading without repair takes.
  std::uint64_t limit = 0;
};

constexpr Sample kSamples[] = {
    // A region rereads the gap after an empty node before recovery deletes it.
    {.grammar = "28110498", .text = "ab ac", .accepted = true},
    // Recursive prefixes with several readings.
    {.grammar = "28111269",
     .text = "c  \n d a\nd c\nd a  \n d d  \n d\nddd d\n"},
    {.grammar = "28111445",
     .text = "b b b d  \n b b\nd\nbd\nb\nb a c b",
     .accepted = true,
     .limit = 1000000},
};

// The steps a reading without repair takes, or zero where there is none.
std::uint64_t steps_of(std::string_view text) {
  using namespace cursiv::engine;
  cursiv::Cst cst(text);
  cursiv::CstBuilder builder(cst);
  reserve_for(builder.stream(), text.size());
  Machine machine(g::kTables, cst.text(), builder.stream(), cursiv::kNoCancel);
  return run(machine) == Exit::accepted ? machine.explored : 0;
}

}  // namespace

int main() {
  const auto parser = g::createParser();
  std::vector<std::string_view> texts;
  for (const auto& [of, text, accepted, limit] : kSamples) {
    if (of != RGRAM_NAME) continue;
    texts.push_back(text);
    if (accepted && !parser->parse(text, cursiv::kNoCancel).accepted) {
      std::printf("rgram %s: the parser gives up on \"%s\"\n", RGRAM_NAME,
                  text.data());
      return 1;
    }
    const auto steps = limit == 0 ? 0 : steps_of(text);
    if (limit != 0 && (steps == 0 || steps > limit)) {
      std::printf("rgram %s: \"%s\" takes %llu steps, or zero for a repair\n",
                  RGRAM_NAME, text.data(),
                  static_cast<unsigned long long>(steps));
      return 1;
    }
  }
  const auto reflection = g::createAstReflection();
  auto tables = g::kTables;
  tables.predict = nullptr;
  const cursiv::engine::Language language{tables, g::kAst, g::kGrammar};
  const cursiv::engine::LanguageParser election(language);
  return cursiv::rgram_lane(
      cursiv::RgramGrammar::draw(RGRAM_SEED, RGRAM_OVERLAPPING), *parser,
      *reflection, 128, texts, g::kTables.predict ? &election : nullptr);
}
#else
int main(int argc, char** argv) {
  std::ifstream in(RGRAM_REFUSED);
  const std::string why(std::istreambuf_iterator<char>(in), {});
  std::printf("rgram %s: refused by the generator\n%s", RGRAM_NAME,
              why.c_str());
  return argc > 1 && std::string_view(argv[1]) == "--may-refuse"
             ? cursiv::kRgramUnjudged
             : 1;
}
#endif
