#include "cursiv/RecoveryLane.hpp"

#include <cstddef>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <source_location>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "cursiv/Check.hpp"
#include "cursiv/ExpectFunction.hpp"
#include "cursiv/parser/Parser.hpp"
#include "cursiv/text/TextOffset.hpp"
#include "cursiv/utils/FunctionRef.hpp"
#include "support/ScratchFolder.hpp"
#include "support/WorkspaceModule.hpp"
#include "support/WrongParser.hpp"

namespace ct = cursiv::test;

namespace {

using Faults = std::vector<std::string>;

constexpr std::string_view kValid = "datatype A entity B { a: A }\n";
constexpr std::string_view kRepairable = "datatype A entity B { a  A }\n";

// What the checks of `run` refuse.
Faults faults_of(cursiv::FunctionRef<void()> run) {
  Faults faults;
  ct::setExpectFunction([&](std::string_view actual, std::string_view expected,
                            std::string_view, const std::source_location&) {
    if (actual != expected) faults.emplace_back(actual);
  });
  run();
  ct::setExpectFunction({});
  return faults;
}

void write(const std::filesystem::path& file, std::string_view text) {
  std::ofstream(file, std::ios::binary) << text;
}

// A folder with the valid document and, if any, a broken one.
std::filesystem::path corpus(std::optional<std::string_view> broken) {
  auto folder = support::scratch_folder("cursiv_recovery_lane");
  write(folder / "valid.ws", kValid);
  if (broken) write(folder / "broken.ws", *broken);
  return folder;
}

void a_repaired_text_says_what_the_repair_did(const cursiv::Parser& parser) {
  const ct::RepairedText clean = ct::repairedText(parser, "datatype A\n");
  CHECK(clean.accepted && clean.covered && !clean.recovered);
  CHECK(clean.tokens == Faults({"datatype", "A"}));
  CHECK(clean.skipped.empty() && clean.diagnostics.empty());

  const ct::RepairedText inserted = ct::repairedText(parser, kRepairable);
  CHECK(inserted.accepted && inserted.covered && inserted.recovered);
  CHECK(inserted.skipped.empty() && inserted.diagnostics.size() == 1);
  CHECK(inserted.diagnostics.front().starts_with("ins::@"));

  const ct::RepairedText deleted =
      ct::repairedText(parser, "datatype A ] datatype B\n");
  CHECK(deleted.tokens == Faults({"datatype", "A", "datatype", "B"}));
  using Spans = std::vector<std::pair<cursiv::TextOffset, cursiv::TextOffset>>;
  CHECK(deleted.skipped == Spans({{11, 12}}));
}

void a_repair_that_is_no_good_is_refused(const cursiv::Parser& parser) {
  struct Case {
    std::optional<std::string_view> broken;
    Faults faults;
  };
  const Case cases[] = {
      {kRepairable, {}},
      {{}, {"none"}},
      {"datatype A entity C { a: A }\n",
       {"a break with nothing said about it"}},
      {"datatype A entity B { a  A } datatype C datatype D datatype E\n",
       {"a repair that guesses its tokens"}},
      {"datatype A }\n", {"a repair that loses half the tokens"}},
  };
  for (const Case& c : cases) {
    const std::string folder = corpus(c.broken).string();
    CHECK(faults_of([&] {
            ct::expectRepairs(parser, folder, "valid.ws", true);
          }) == c.faults);
  }
}

// `write` accepts the repairs as they are; without it they are compared.
void a_repair_that_moved_is_refused(const cursiv::Parser& parser) {
  const auto folder = corpus(kRepairable);
  const auto check = [&](bool accept) {
    return faults_of([&] {
      ct::expectRepairs(parser, folder.string(), "valid.ws", accept);
    });
  };
  CHECK(check(true).empty());
  CHECK(check(false).empty());
  // The same rows, with another repair in one.
  const auto reference = folder / "REFERENCE.txt";
  std::string rows = ct::readFile(reference.string());
  rows.replace(rows.find("ins:"), 3, "del");
  write(reference, rows);
  CHECK(check(false) == Faults({"other repairs"}));
}

void every_mutation_is_judged(const cursiv::Parser& parser) {
  const auto faults = [](const cursiv::Parser& judged, std::string_view text) {
    return faults_of([&] { ct::mutationOracle(judged, text); });
  };
  CHECK(faults(parser, "datatype A").empty());
  CHECK(faults(parser, "datatype") == Faults({"not clean"}));
  // One mutation refused, and one read short of its end.
  const support::WrongParser refuses(
      parser, [](std::string_view text) -> std::optional<std::string_view> {
        if (text == "datatype ") return std::nullopt;
        return text;
      });
  CHECK(faults(refuses, "datatype A") == Faults({"a refused text"}));
  const support::WrongParser stops(
      parser, [](std::string_view text) -> std::optional<std::string_view> {
        return text == "datatype A;" ? text.substr(0, 10) : text;
      });
  CHECK(faults(stops, "datatype A").size() == 1);
}

}  // namespace

int main() {
  const std::unique_ptr<cursiv::Parser> parser =
      support::create_workspace_parser();
  a_repaired_text_says_what_the_repair_did(*parser);
  a_repair_that_is_no_good_is_refused(*parser);
  a_repair_that_moved_is_refused(*parser);
  every_mutation_is_judged(*parser);
  return ct::report("RecoveryLane_test");
}
