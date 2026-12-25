// The statemachine language's two checks, each reporting and each silent.
// States and events share one namespace, so a state and an event of the same
// name collide.

#include <cstddef>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "cursiv/Check.hpp"
#include "cursiv/ExpectDiagnosticOptions.hpp"
#include "cursiv/ExpectFormatting.hpp"
#include "cursiv/ExpectedRename.hpp"
#include "cursiv/ValidationHelper.hpp"
#include "cursiv/ValidationResult.hpp"
#include "cursiv/services/CoreLanguage.hpp"
#include "cursiv/text/TextOffset.hpp"
#include "cursiv/workspace/Document.hpp"
#include "statemachine/CoreServices.hpp"
#include "statemachine/Generator.hpp"
#include "statemachine/LspModule.hpp"

namespace {

namespace ct = cursiv::test;

using Services = sm::StateMachineCoreServices;
using Shared = sm::StateMachineSharedCoreServices;

struct World {
  cursiv::CoreLanguage<Services, Shared> services =
      cursiv::createLanguage<Services, Shared, sm::install_core_module>();

  [[nodiscard]] ct::ValidationResult validate(std::string text) const {
    return ct::validationHelper(services.language, std::move(text));
  }
};

// How many findings carry that message, whatever else they carry.
std::size_t count(const ct::ValidationResult& said, std::string_view message) {
  return ct::filterByOptions(said, {.message = std::string(message)}).size();
}

// The span a finding must cover, as the filter every check below states it in.
ct::ExpectDiagnosticOptionsWithoutContent at(std::size_t offset,
                                             std::size_t length) {
  return {.offset = static_cast<cursiv::TextOffset>(offset),
          .length = static_cast<cursiv::TextOffset>(length)};
}

void a_command_can_take_an_event_name() {
  const auto services = sm::create_lsp_services();
  ct::expectRename(
      services.language,
      {.text = "statemachine Lamp\nevents Start\ncommands <|<|>Blink|>\n"
               "initialState Off\nstate Off\nactions { <|Blink|> }\n"
               "Start => Off\nend\n",
       .newName = "Start"});
}

// A comment is indented with the event or the transition it describes, and
// stays next to the state it describes.
void a_comment_follows_what_it_describes() {
  const auto services = sm::create_lsp_services();
  const std::string shaped =
      "statemachine Lamp\n"
      "events\n"
      "    // The operator pressed the button.\n"
      "    press\n"
      "initialState Off\n"
      "\n"
      "// The lamp is dark.\n"
      "state Off\n"
      "    // Any press lights it.\n"
      "    press => On\n"
      "    // Nothing else does.\n"
      "end\n"
      "\n"
      "state On actions { press }\n"
      "    press => Off\n"
      "end\n"
      "\n"
      "state Broken end\n";
  for (const std::string& before :
       {shaped, std::string("statemachine Lamp\n"
                            "events\n"
                            "// The operator pressed the button.\n"
                            "press\n"
                            "initialState Off\n"
                            "\n"
                            "// The lamp is dark.\n"
                            "state Off\n"
                            "// Any press lights it.\n"
                            "press => On\n"
                            "// Nothing else does.\n"
                            "end\n"
                            "state On actions { press } press => Off end\n"
                            "state Broken\n"
                            "end\n")})
    ct::expectFormatting(services.language,
                         {.before = before, .after = shaped});
}

// The case a table per family lets through: one name, two families.
void a_state_and_an_event_of_one_name_collide() {
  const World world;
  const std::string text =
      "statemachine M\n"
      "events Foo\n"
      "initialState Foo\n"
      "state Foo end\n";
  const ct::ValidationResult said = world.validate(text);

  constexpr std::string_view kMessage = "Duplicate identifier name: Foo";
  CHECK(count(said, kMessage) == 2);
  ct::expectError(said, kMessage, at(text.find("Foo"), 3));   // the event
  ct::expectError(said, kMessage, at(text.rfind("Foo"), 3));  // the state
}

void two_states_of_one_name_still_collide() {
  const World world;
  const ct::ValidationResult said = world.validate(
      "statemachine M\n"
      "initialState A\n"
      "state A end\n"
      "state A end\n");
  CHECK(count(said, "Duplicate identifier name: A") == 2);
}

void two_events_of_one_name_still_collide() {
  const World world;
  const ct::ValidationResult said = world.validate(
      "statemachine M\n"
      "events E E\n"
      "initialState A\n"
      "state A end\n");
  CHECK(count(said, "Duplicate identifier name: E") == 2);
}

void distinct_names_say_nothing() {
  const World world;
  ct::expectNoIssues(
      world.validate("statemachine M\n"
                     "events Go\n"
                     "initialState Idle\n"
                     "state Idle Go => Idle end\n"));
}

void a_lowercase_state_is_a_warning_on_its_name() {
  const World world;
  const std::string text =
      "statemachine M\n"
      "initialState idle\n"
      "state idle end\n";
  const ct::ValidationResult said = world.validate(text);

  constexpr std::string_view kMessage =
      "State name should start with a capital letter.";
  CHECK(count(said, kMessage) == 1);
  ct::expectWarning(said, kMessage, at(text.rfind("idle"), 4));
}

void a_capitalised_state_says_nothing() {
  const World world;
  ct::expectNoIssues(
      world.validate("statemachine M\n"
                     "initialState Idle\n"
                     "state Idle end\n"));
}

void a_keyword_prefix_is_part_of_the_identifier() {
  const World world;
  ct::expectNoIssues(
      world.validate("statemachine M\n"
                     "events commandsX end1 actions_\n"
                     "CoMmAnDs initialState2\n"
                     "InItIaLsTaTe Idle\n"
                     "state Idle AcTiOnS { initialState2 }\n"
                     "  end1 => Idle\n"
                     "  actions_ => Idle\n"
                     "  commandsX => Idle\n"
                     "EnD"));
}

const sm::ast::Statemachine& machine_of(const ct::ValidationResult& said) {
  return static_cast<const sm::ast::Statemachine&>(
      *said.document->parseResult.value);
}

// The program each shipped machine becomes, whole and byte for byte: generated
// code rarely changes, and a change anywhere in it is one to read.
void the_shipped_machines_generate_their_golden_programs() {
  const std::filesystem::path root(CURSIV_EXAMPLE_DIR);
  for (const std::string_view name : {"doors", "trafficlight"}) {
    const World world;
    const ct::ValidationResult said = world.validate(ct::readFile(
        (root / "example" / (std::string(name) + ".statemachine")).string()));
    CHECK(said.document->parseResult.value != nullptr);
    if (said.document->parseResult.value == nullptr) continue;
    CHECK(sm::generate_cpp_content(machine_of(said))
          == ct::readFile(
              (root / "tests" / "golden" / (std::string(name) + ".cpp"))
                  .string()));
  }
}

// Two transitions on one event make one handler, the first: a second override
// of one method would not compile. Each state keeps its own handlers.
void one_event_makes_one_handler_per_state() {
  const World world;
  const ct::ValidationResult said = world.validate(
      "statemachine M events go stop initialState A\n"
      "state A go => B go => A stop /* stop here */ => A end\n"
      "state B go => /* back */ A end\n");
  CHECK(said.document->parseResult.value != nullptr);
  if (said.document->parseResult.value == nullptr) return;
  const auto& parsed = said.document->parseResult;
  CHECK(parsed.diagnostics.empty());
  const auto& cst = parsed.cst();
  std::vector<std::string_view> comments;
  for (cursiv::NodeId i = 0; i < cst.size(); ++i)
    if (cst[i].isHidden()) comments.push_back(cst.text(i));
  CHECK((comments
         == std::vector<std::string_view>{"/* stop here */", "/* back */"}));
  const std::string program = sm::generate_cpp_content(machine_of(said));
  const auto occurrences = [&program](std::string_view text) {
    std::size_t found = 0;
    for (auto at = program.find(text); at != std::string::npos;
         at = program.find(text, at + text.size()))
      ++found;
    return found;
  };
  CHECK(occurrences("void go() override;") == 2);
  CHECK(occurrences("void stop() override;") == 1);
  CHECK(occurrences("void A::go() {\n    statemachine->transition_to(new B);")
        == 1);
  CHECK(occurrences("void A::go() {") == 1);
  CHECK(occurrences("void B::go() {\n    statemachine->transition_to(new A);")
        == 1);
}

// A program that cannot be made, or cannot be written, is an error -- and the
// one written before stays whole.
void a_failed_generation_is_an_error_and_keeps_the_old_output() {
  const std::filesystem::path folder =
      std::filesystem::path(CURSIV_TEST_SCRATCH_DIR) / "generated";
  std::filesystem::create_directories(folder);
  const std::filesystem::path output = folder / "machine.cpp";
  std::filesystem::remove(output);
  std::ofstream(output, std::ios::binary) << "older\n";

  const World world;
  const ct::ValidationResult said =
      world.validate("statemachine M\ninitialState Nowhere\n");
  bool refused = false;
  try {
    (void)sm::generate_cpp(machine_of(said), "machine.statemachine",
                           folder.string());
  } catch (const std::runtime_error&) {
    refused = true;
  }
  CHECK(refused);
  CHECK(ct::readFile(output.string()) == "older\n");

#if defined(__linux__)
  // A disk that is full: the file opens, and the write fails.
  std::filesystem::remove(output);
  std::error_code linked;
  std::filesystem::create_symlink("/dev/full", output, linked);
  if (!linked) {
    const ct::ValidationResult valid =
        world.validate("statemachine M\ninitialState S\nstate S end\n");
    bool failed = false;
    try {
      (void)sm::generate_cpp(machine_of(valid), "machine.statemachine",
                             folder.string());
    } catch (const std::runtime_error&) {
      failed = true;
    }
    CHECK(failed);
  }
  std::filesystem::remove(output);
#endif
}

}  // namespace

int main() {
  cursiv::test::countExpectations();
  a_command_can_take_an_event_name();
  a_comment_follows_what_it_describes();
  a_state_and_an_event_of_one_name_collide();
  two_states_of_one_name_still_collide();
  two_events_of_one_name_still_collide();
  distinct_names_say_nothing();
  a_lowercase_state_is_a_warning_on_its_name();
  a_capitalised_state_says_nothing();
  a_keyword_prefix_is_part_of_the_identifier();
  the_shipped_machines_generate_their_golden_programs();
  one_event_makes_one_handler_per_state();
  a_failed_generation_is_an_error_and_keeps_the_old_output();
  return cursiv::test::report("statemachine_grammar_test");
}
