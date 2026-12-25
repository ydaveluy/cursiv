#include "cursiv/ExpectedCompletion.hpp"

#include <memory>

#include "cursiv/Check.hpp"
#include "cursiv/completion/CompletionProvider.hpp"
#include "cursiv/protocol/Types.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/workspace/Document.hpp"
#include "support/ModuleWorld.hpp"
#include "support/TestHelpers.hpp"

namespace lsp = cursiv::lsp;

namespace ct = cursiv::test;

namespace {

using support::passes;
using World = support::ModuleWorld;

void the_caret_is_offered_what_may_stand_there() {
  World world;
  bool offersString = false;
  const ct::ExpectedCompletionCallback offered{
      .text =
          "datatype String\n"
          "entity Person {\n"
          "  name: <|>\n"
          "}\n",
      .assertion = [&offersString](const lsp::CompletionList& list) {
        for (const lsp::CompletionItem& item : list.items)
          if (item.label == "String") offersString = true;
      }};
  CHECK(passes([&] { ct::expectCompletion(world.language, offered); }));
  CHECK(offersString);

  // The list arm, on a caret whose answer is one word.
  CHECK(passes([&] {
    ct::expectCompletion(
        world.language,
        ct::ExpectedCompletionItems{
            .text = "entity Person { name: String }\ndatatyp<|>\n",
            .expectedItems = {"datatype"}});
  }));
  // A list one item longer is refused, even an empty item.
  CHECK(!passes([&] {
    ct::expectCompletion(
        world.language,
        ct::ExpectedCompletionItems{
            .text = "entity Person { name: String }\ndatatyp<|>\n",
            .expectedItems = {"", "datatype"}});
  }));

  struct Ranked final : cursiv::CompletionProvider {
    lsp::CompletionList getCompletion(
        const cursiv::Document&, const lsp::CompletionParams&,
        const cursiv::CancellationToken&) const override {
      lsp::CompletionList list;
      for (const auto* label : {"z", "explicit", "a"})
        list.items.emplace_back().label = label;
      list.items[1].sortText = "middle";
      return list;
    }
  };
  world.language.completionProvider = std::make_unique<Ranked>();
  CHECK(passes([&] {
    ct::expectCompletion(
        world.language,
        ct::ExpectedCompletionItems{.text = "datatype <|>String",
                                    .expectedItems = {"a", "explicit", "z"}});
  }));
}

}  // namespace

int main() {
  the_caret_is_offered_what_may_stand_there();
  return cursiv::test::report("ExpectedCompletion_test");
}
