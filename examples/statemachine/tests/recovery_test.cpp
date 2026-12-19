#include <cstdio>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "cursiv/MutationOracle.hpp"
#include "cursiv/RecoveryLane.hpp"
#include "statemachine/ast.hpp"
#include "statemachine/generated/SM/Module.hpp"

namespace {
using namespace cursiv::test;

void run(Lane& lane) {
  lane.lang = "statemachine";
  const std::unique_ptr<cursiv::Parser> engine =
      sm::generated::SM::createParser();
  for (const std::string_view suffix : {"", "\n"}) {
    std::string text = "statemachine Lamp\ninitialState Off\nstate Off\nen";
    const auto end = text.size();
    text += suffix;
    const auto result = engine->parse(text, cursiv::kNoCancel);
    const auto* model = result.valueAs<sm::ast::Statemachine>();
    CHECK(model && model->states.size() == 1
          && model->states.front()->transitions.empty());
    CHECK(result.accepted && result.diagnostics.size() == 1);
    if (result.diagnostics.size() == 1) {
      const auto& d = result.diagnostics.front();
      CHECK(d.kind == cursiv::DiagnosticKind::Replaced && d.begin == end - 2
            && d.end == end);
      const auto spellings = engine->getGrammar().terminalSpellings(d.element);
      CHECK(!spellings.empty() && spellings.front() == "end");
    }
  }
  {
    const auto seed = document("valid.statemachine");
    const auto before = engine->parse(seed, cursiv::kNoCancel);
    const auto* expected = before.valueAs<sm::ast::Statemachine>();
    CHECK(expected);
    for (const bool replace : {false, true}) {
      auto text = seed;
      if (replace)
        text[11] = 'a';
      else
        text.insert(0, 1, 'a');
      const auto result = engine->parse(text, cursiv::kNoCancel);
      const auto* model = result.valueAs<sm::ast::Statemachine>();
      CHECK(result.accepted && model);
      if (!model || !expected) continue;
      // A letter written before the head, or in place of one of its
      // letters, misspells the keyword: it is read over the word, and the
      // machine keeps its name and its events.
      CHECK(model->name == expected->name);
      CHECK(model->events.size() == expected->events.size());
      CHECK(model->states.size() == expected->states.size());
      if (model->events.size() == expected->events.size())
        for (std::size_t i = 0; i < expected->events.size(); ++i)
          CHECK(model->events[i]->name == expected->events[i]->name);
      if (model->states.size() == expected->states.size())
        for (std::size_t i = 0; i < model->states.size(); ++i) {
          CHECK(model->states[i]->name == expected->states[i]->name);
          CHECK(model->states[i]->transitions.size()
                == expected->states[i]->transitions.size());
        }
    }
  }
  // A word two letters off a keyword is read as it. A word unlike it gets the
  // keyword inserted before it, or is replaced by it when a name follows and
  // only that keyword may stand there. A misspelt keyword that reads as a
  // name is read as the keyword once a later token is refused: a letter left
  // out, one written before it, its first two swapped; a name that resembles
  // another keyword before it, after it or not.
  for (const auto& [text, want] :
       {std::pair<std::string_view, std::vector<std::string>>{
            "statemacne Lamp\n\nevents toggle",
            {"rep:statemachine@0<Expecting 'statemachine' but found "
             "'statemacne'.>",
             "ins:initialState@30<Expecting 'initialState'.>"}},
        {"statemacne Lamp",
         {"rep:statemachine@0<Expecting 'statemachine' but found "
          "'statemacne'.>",
          "ins:initialState@15<Expecting 'initialState'.>"}},
        {"Lamp\n\nevents toggle",
         {"ins:statemachine@0<Expecting 'statemachine'.>",
          "ins:initialState@19<Expecting 'initialState'.>"}},
        {"xyzzy Lamp\n\nevents toggle",
         {"rep:statemachine@0<Expecting 'statemachine' but found 'xyzzy'.>",
          "ins:initialState@25<Expecting 'initialState'.>"}},
        {"statemachine Lamp\n\nevents toggle\n\ninitialStat Off\n\nstate Off\n"
         "end\n",
         {"rep:initialState@34<Expecting 'initialState' but found "
          "'initialStat'.>"}},
        {"statemachine Lamp\n\nevents toggle\n\ncommands blink\n\n"
         "initialState Off\n\nstate Off\n    actons { blink }\n"
         "    toggle => Off\nend\n",
         {"rep:actions@82<Expecting 'actions' but found 'actons'.>"}},
        {"statemachine Lamp\n\nevents toggle\n\ncommands blink\n\n"
         "initialState Off\n\nstate Off\n    xactions { blink }\n"
         "    toggle => Off\nend\n",
         {"rep:actions@82<Expecting 'actions' but found 'xactions'.>"}},
        {"statemachine Lamp\n\nevents toggle\n\ncommands blink\n\n"
         "initialState Off\n\nstate Off\n    cations { blink }\n"
         "    toggle => Off\nend\n",
         {"rep:actions@82<Expecting 'actions' but found 'cations'.>"}},
        {"statemachine Lamp\n\nevents stat\n\ninitialStat Off\n\nstate "
         "Off\nend\n",
         {"rep:initialState@32<Expecting 'initialState' but found "
          "'initialStat'.>"}},
        {"statemachine Lamp\n\nevents toggle\n\ninitialStat stat\n\nstate "
         "stat\n"
         "end\n",
         {"rep:initialState@34<Expecting 'initialState' but found "
          "'initialStat'.>"}}}) {
    const Proj p = project(*engine, std::string(text));
    CHECK(p.accepted && p.value);
    CHECK(p.diags == want);
    if (p.diags != want)
      for (const std::string& d : p.diags)
        std::printf("  said %s\n", d.c_str());
  }
  language(lane, *engine, "valid.statemachine",
           {"01_typo1.statemachine", "02_typo2.statemachine",
            "03_closer_block.statemachine", "04_closer_eof.statemachine",
            "05_extra_token.statemachine", "06_truncated.statemachine",
            "07_two_faults.statemachine", "08_head_fault.statemachine",
            "09_list_delim.statemachine", "10_noise.statemachine",
            "11_head_typo.statemachine"});
  mutationOracle(*engine, "statemachine", document("valid.statemachine"));
}
}  // namespace

int main(int argc, char** argv) {
  cursiv::test::Lane lane;
  lane.write = argc > 1 && std::string_view(argv[1]) == "--write";
  run(lane);
  lane.close();
  return cursiv::test::report("statemachine_recovery_test");
}
