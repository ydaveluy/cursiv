#include <cstdio>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "cursiv/Check.hpp"
#include "cursiv/RecoveryLane.hpp"
#include "statemachine/ast.hpp"
#include "statemachine/generated/SM/Module.hpp"

namespace {
using namespace cursiv::test;

// A keyword cut short by the end of the text is read as the keyword.
void a_truncated_end_is_completed(const cursiv::Parser& parser) {
  for (const std::string_view suffix : {"", "\n"}) {
    std::string text = "statemachine Lamp\ninitialState Off\nstate Off\nen";
    const auto end = text.size();
    text += suffix;
    const auto result = parser.parse(text, cursiv::kNoCancel);
    const auto* model = result.valueAs<sm::ast::Statemachine>();
    CHECK(model && model->states.size() == 1
          && model->states.front()->transitions.empty());
    CHECK(result.accepted && result.diagnostics.size() == 1);
    if (result.diagnostics.size() == 1) {
      const auto& d = result.diagnostics.front();
      CHECK(d.kind == cursiv::DiagnosticKind::Replaced && d.begin == end - 2
            && d.end == end);
      const auto spellings = parser.getGrammar().terminalSpellings(d.element);
      CHECK(!spellings.empty() && spellings.front() == "end");
    }
  }
}

// A letter written before the head, or in place of one of its letters,
// misspells the keyword: the machine keeps its name, events and states.
void a_misspelt_head_keeps_the_machine(const cursiv::Parser& parser) {
  const auto seed =
      readFile(std::string(CURSIV_RECOVERY_CORPUS) + "/valid.statemachine");
  const auto before = parser.parse(seed, cursiv::kNoCancel);
  const auto* expected = before.valueAs<sm::ast::Statemachine>();
  CHECK(expected);
  for (const bool replace : {false, true}) {
    auto text = seed;
    if (replace)
      text[11] = 'a';
    else
      text.insert(0, 1, 'a');
    const auto result = parser.parse(text, cursiv::kNoCancel);
    const auto* model = result.valueAs<sm::ast::Statemachine>();
    CHECK(result.accepted && model);
    if (!model || !expected) continue;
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

// A keyword left out at the head stands past the comments in front of the text,
// each kept once.
void a_missing_head_stands_past_the_comments(const cursiv::Parser& parser) {
  const std::string_view text =
      "/* a */ /* b */ Lamp\ninitialState Off\nstate Off\nend\n";
  const auto result = parser.parse(text, cursiv::kNoCancel);
  CHECK(result.accepted && result.cst().recovered());
  const auto& cst = result.cst();
  CHECK(cst.size() > 3);
  if (cst.size() <= 3) return;
  CHECK(cst[0].isHidden() && cst.text(cst[0]) == "/* a */");
  CHECK(cst[1].isHidden() && cst.text(cst[1]) == "/* b */");
  CHECK(!cst[2].isHidden() && cst[2].isRecovered() && cst[2].begin == 15
        && cst[2].end == 15);
}

// A word two letters off a keyword is read as it. A word unlike it gets the
// keyword inserted before it, or is replaced by it when a name follows and
// only that keyword may stand there. A misspelt keyword that reads as a
// name is read as the keyword once a later token is refused: a letter left
// out, one written before it, its first two swapped; a name that resembles
// another keyword before it, after it or not.
void a_misspelt_keyword_is_named(const cursiv::Parser& parser) {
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
    const RepairedText read = repairedText(parser, text);
    CHECK(read.accepted);
    CHECK(read.diagnostics == want);
    if (read.diagnostics != want)
      for (const std::string& d : read.diagnostics)
        std::printf("  said %s\n", d.c_str());
  }
}

// Where a name is left out, the keyword after it is not taken for the name:
// the states that follow stay whole.
void a_name_left_out_keeps_the_next_keyword(const cursiv::Parser& parser) {
  const std::string head =
      "statemachine Doors\nevents open close\ninitialState Closed\n";
  const std::string open = "state Open\n  close => Closed\nend\n";
  for (const auto& [text, names] :
       {std::pair{head + "state Closed\n  open =>\nend\n" + open,
                  std::vector<std::string_view>{"Closed", "Open"}},
        std::pair{head + "state\n" + open + "state Closed\nend\n",
                  std::vector<std::string_view>{"Open", "Closed"}}}) {
    const auto result = parser.parse(text, cursiv::kNoCancel);
    const auto* model = result.valueAs<sm::ast::Statemachine>();
    std::vector<std::string_view> read;
    std::size_t transitions = 0;
    if (model != nullptr)
      for (const auto& state : model->states) {
        read.push_back(state->name);
        transitions += state->transitions.size();
      }
    CHECK(read == names);
    CHECK(transitions == (names.front() == "Closed" ? 2u : 1u));
    CHECK(result.diagnostics.size() == 1);
  }
}

// A word in place of the only keyword that may come is read as that keyword,
// even where the text could also end.
void a_word_stands_for_the_only_keyword(const cursiv::Parser& parser) {
  const auto result = parser.parse(
      "statemachine Light\nevents switchCapacity\ninitialState Off\n"
      "ate Off\n  switchCapacity => Off\nend\n",
      cursiv::kNoCancel);
  const auto* model = result.valueAs<sm::ast::Statemachine>();
  CHECK(model != nullptr && model->states.size() == 1);
  if (model != nullptr && model->states.size() == 1) {
    CHECK(model->states.front()->name == "Off");
    CHECK(model->states.front()->transitions.size() == 1);
  }
  CHECK(result.diagnostics.size() == 1);
  CHECK(!result.diagnostics.empty()
        && result.diagnostics.front().kind == cursiv::DiagnosticKind::Replaced);
}
}  // namespace

int main(int argc, char** argv) {
  countExpectations();
  const std::unique_ptr<cursiv::Parser> parser =
      sm::generated::SM::createParser();
  a_truncated_end_is_completed(*parser);
  a_misspelt_head_keeps_the_machine(*parser);
  a_missing_head_stands_past_the_comments(*parser);
  a_misspelt_keyword_is_named(*parser);
  a_name_left_out_keeps_the_next_keyword(*parser);
  a_word_stands_for_the_only_keyword(*parser);
  expectRepairs(*parser, CURSIV_RECOVERY_CORPUS, "valid.statemachine",
                argc > 1 && std::string_view(argv[1]) == "--write");
  return report("statemachine_recovery_test");
}
