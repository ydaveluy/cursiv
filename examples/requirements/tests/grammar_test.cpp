// The four checks of the two-language example, two of which read across `.req`
// and `.tst` files and follow their edits. Then the summary it generates and
// the spacing of a `testfile` clause.

#include <algorithm>
#include <cstddef>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "World.hpp"
#include "cursiv/Check.hpp"
#include "cursiv/ExpectDiagnosticOptions.hpp"
#include "cursiv/ExpectFormatting.hpp"
#include "cursiv/ValidationResult.hpp"
#include "cursiv/text/TextOffset.hpp"
#include "cursiv/utils/UriUtils.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/DocumentBuilder.hpp"
#include "cursiv/workspace/DocumentState.hpp"
#include "cursiv/workspace/Documents.hpp"
#include "cursiv/workspace/MemoryFileSystemProvider.hpp"
#include "requirements/CoreModule.hpp"
#include "requirements/Generator.hpp"
#include "requirements/LspModule.hpp"
#include "requirements/ast.hpp"

namespace {

namespace ct = cursiv::test;
using support::World;

// The findings with one message, as the filter every check states it in.
ct::ExpectDiagnosticOptions ofMessage(std::string_view message) {
  return {.message = std::string(message)};
}

std::size_t count(const ct::ValidationResult& said, std::string_view message) {
  return ct::filterByOptions(said, ofMessage(message)).size();
}

// The span a finding must cover.
ct::ExpectDiagnosticOptionsWithoutContent at(std::size_t offset,
                                             std::size_t length) {
  return {.offset = static_cast<cursiv::TextOffset>(offset),
          .length = static_cast<cursiv::TextOffset>(length)};
}

constexpr std::string_view kRequirements =
    "environment Win: \"a pc\"\n"
    "environment Linux: \"the ci\"\n"
    "req Req1 \"covered\" applicable for Win\n"
    "req Alpha \"neither numbered nor covered\"\n";

// The `.req` half: a name with no digit, and a requirement no test names.
void a_requirement_says_what_it_lacks() {
  World world;
  world.add("file:///w/a.req", std::string(kRequirements));
  world.add("file:///w/a.tst", "tst T1 tests Req1 applicable for Win\n");
  world.build();
  const ct::ValidationResult said = world.said("file:///w/a.req");

  constexpr std::string_view kUnnumbered =
      "Requirement name Alpha should contain a number.";
  CHECK(count(said, kUnnumbered) == 1);
  ct::expectWarning(said, kUnnumbered, at(kRequirements.find("Alpha"), 5));
  CHECK(count(said, "Requirement Alpha not covered by a test.") == 1);

  // ...and the one the test does name reports neither.
  ct::expectNoIssues(
      said, ofMessage("Requirement name Req1 should contain a number."));
  ct::expectNoIssues(said,
                     ofMessage("Requirement Req1 not covered by a test."));
}

// The same `.req`, with nothing beside it: coverage is a fact about the
// workspace, so removing the test changes the answer for a requirement the
// document itself did not touch.
void an_uncovered_requirement_is_the_workspace_speaking() {
  World world;
  world.add("file:///w/a.req", std::string(kRequirements));
  world.build();
  CHECK(count(world.said("file:///w/a.req"),
              "Requirement Req1 not covered by a test.")
        == 1);
}

// The `.tst` half: a name with no digit, and an environment none of the
// requirements it names is applicable for.
void a_test_says_what_it_lacks() {
  World world;
  world.add("file:///w/a.req", std::string(kRequirements));
  constexpr std::string_view kTests =
      "tst Beta tests Req1 applicable for Linux\n";
  world.add("file:///w/a.tst", std::string(kTests));
  world.build();
  const ct::ValidationResult said = world.said("file:///w/a.tst");

  constexpr std::string_view kUnnumbered =
      "Test name Beta should contain a number.";
  CHECK(count(said, kUnnumbered) == 1);
  ct::expectWarning(said, kUnnumbered, at(kTests.find("Beta"), 4));

  constexpr std::string_view kUnusedEnvironment =
      "Test Beta references environment Linux which is not used by any "
      "referenced requirement.";
  CHECK(count(said, kUnusedEnvironment) == 1);
  ct::expectWarning(said, kUnusedEnvironment, at(kTests.find("Linux"), 5));

  // A long list reports the same, at each unused entry.
  World many;
  many.add("file:///w/a.req", std::string(kRequirements));
  std::string list = "tst T2 tests Req1 applicable for Win";
  for (int entry = 0; entry < 10; ++entry)
    list += entry % 3 == 0 ? ", Linux" : ", Win";
  many.add("file:///w/a.tst", list + "\n");
  many.build();
  const ct::ValidationResult manySaid = many.said("file:///w/a.tst");
  constexpr std::string_view kUnusedInList =
      "Test T2 references environment Linux which is not used by any "
      "referenced requirement.";
  CHECK(count(manySaid, kUnusedInList) == 4);
  for (std::size_t pos = list.find("Linux"); pos != std::string::npos;
       pos = list.find("Linux", pos + 1))
    ct::expectWarning(manySaid, kUnusedInList, at(pos, 5));
}

// The numbered test naming an environment its requirement declares: nothing to
// report, on either side.
void a_covered_and_numbered_pair_says_nothing() {
  World world;
  world.add("file:///w/a.req",
            "environment Win: \"a pc\"\n"
            "req Req1 \"covered\" applicable for Win\n");
  world.add("file:///w/a.tst", "tst T1 tests Req1 applicable for Win\n");
  world.build();

  ct::expectNoIssues(world.said("file:///w/a.req"));
  ct::expectNoIssues(world.said("file:///w/a.tst"));
}

// A workspace on a disk the test writes: each write is reported as an editor
// saving those files would report it.
struct Disk {
  cursiv::MemoryFileSystemProvider* files = nullptr;
  req::RequirementsCoreLanguage services = make(files);

  static req::RequirementsCoreLanguage make(
      cursiv::MemoryFileSystemProvider*& files) {
    auto disk = std::make_unique<cursiv::MemoryFileSystemProvider>();
    files = disk.get();
    return req::create_core_services(std::move(disk));
  }

  void write(std::string_view uri, std::string text) {
    files->addFile(uri, std::move(text));
    const std::string_view changed[] = {uri};
    services.shared->documentBuilder->update(changed, {}, cursiv::kNoCancel);
  }

  void remove(std::string_view uri) {
    const std::string_view deleted[] = {uri};
    services.shared->documentBuilder->update({}, deleted, cursiv::kNoCancel);
  }

  [[nodiscard]] std::size_t said(std::string_view uri,
                                 std::string_view message) const {
    const auto document = services.shared->documents->getDocument(uri);
    CHECK(document != nullptr);
    if (document == nullptr) return 0;
    return static_cast<std::size_t>(std::ranges::count_if(
        document->diagnostics,
        [&](const cursiv::Diagnostic& d) { return d.message == message; }));
  }
};

void coverage_follows_the_tests_that_change() {
  constexpr std::string_view kReq = "file:///w/a.req";
  constexpr std::string_view kTst = "file:///w/a.tst";
  constexpr std::string_view kUncovered =
      "Requirement R1 not covered by a test.";
  Disk disk;
  disk.write(kReq, "req R1 \"covered later\"\n");
  CHECK(disk.said(kReq, kUncovered) == 1);
  using enum cursiv::DocumentState;
  int validations = 0;
  std::vector<cursiv::Subscription> phases;
  for (const auto state : {Parsed, IndexedContent, ComputedScopes, Linked,
                           IndexedReferences, Validated})
    phases.push_back(disk.services.shared->documentBuilder->onDocumentPhase(
        state, [&validations, state](const cursiv::Document& document,
                                     const cursiv::CancellationToken&) {
          if (!document.uri.ends_with(".req")) return;
          CHECK(state == Validated);
          ++validations;
        }));
  disk.write(kTst, "tst T1 tests R1\n");
  CHECK(disk.said(kReq, kUncovered) == 0);
  disk.write(kTst, "tst T1 tests R2\n");
  CHECK(disk.said(kReq, kUncovered) == 1);
  disk.write(kTst, "tst T1 tests R1\n");
  CHECK(disk.said(kReq, kUncovered) == 0);
  disk.remove(kTst);
  CHECK(disk.said(kReq, kUncovered) == 1);
  CHECK(validations == 4);
}

// The test stays unchanged while a `.req` is reparsed: coverage must follow
// the new requirement nodes, including a renamed target the old test misses.
void coverage_follows_a_requirements_only_update() {
  constexpr std::string_view kReq = "file:///w/a.req";
  constexpr std::string_view kTst = "file:///w/a.tst";
  constexpr std::string_view kR1 = "Requirement R1 not covered by a test.";
  constexpr std::string_view kR2 = "Requirement R2 not covered by a test.";
  Disk disk;
  disk.write(kReq, "req R1 \"original\"\n");
  disk.write(kTst, "tst T1 tests R1\n");
  CHECK(disk.said(kReq, kR1) == 0);
  disk.write(kReq, "req R1 \"reparsed requirement\"\n");
  CHECK(disk.said(kReq, kR1) == 0);
  disk.write(kReq, "req R2 \"renamed\"\n");
  CHECK(disk.said(kReq, kR2) == 1);
  disk.write(kReq, "req R1 \"restored\"\n");
  CHECK(disk.said(kReq, kR1) == 0);
}

// Two `.req` files declare R1, and the test's R1 resolves to the first in URI
// order. Renaming, restoring or deleting that one moves the coverage to the
// other file and back, though the test is never edited.
void coverage_follows_a_test_retargeted_to_a_homonym() {
  constexpr std::string_view kA = "file:///w/a.req";
  constexpr std::string_view kB = "file:///w/b.req";
  constexpr std::string_view kTst = "file:///w/t.tst";
  constexpr std::string_view kR1 = "Requirement R1 not covered by a test.";
  constexpr std::string_view kR2 = "Requirement R2 not covered by a test.";
  Disk disk;
  disk.write(kA, "req R1 \"first\"\n");
  disk.write(kB, "req R1 \"second\"\n");
  disk.write(kTst, "tst T1 tests R1\n");
  // The document the test's one reference resolves into.
  const auto target = [&]() -> std::string {
    const auto test = disk.services.shared->documents->getDocument(kTst);
    const auto* const model =
        test == nullptr ? nullptr
                        : test->parseResult.valueAs<req::ast::TestModel>();
    if (model == nullptr || model->tests.empty()
        || model->tests.front()->requirements.empty())
      return {};
    const cursiv::AstNode* const node =
        model->tests.front()->requirements.front().get();
    const cursiv::Document* const nodeDocument =
        node == nullptr ? nullptr : node->getDocument();
    return nodeDocument == nullptr ? std::string{} : nodeDocument->uri;
  };
  CHECK(target() == kA);
  CHECK(disk.said(kA, kR1) == 0);
  CHECK(disk.said(kB, kR1) == 1);

  disk.write(kA, "req R2 \"renamed\"\n");
  CHECK(target() == kB);
  CHECK(disk.said(kA, kR2) == 1);
  CHECK(disk.said(kB, kR1) == 0);

  disk.write(kA, "req R1 \"restored\"\n");
  CHECK(target() == kA);
  CHECK(disk.said(kA, kR1) == 0);
  CHECK(disk.said(kB, kR1) == 1);

  disk.remove(kA);
  CHECK(target() == kB);
  CHECK(disk.said(kB, kR1) == 0);
}

// The same through `build`, as a first scan or a command line builds: a test
// built after the `.req` it covers clears the warning, and the `.req` is
// validated again by that build, not left without findings.
void coverage_follows_a_test_built_later() {
  constexpr std::string_view kUncovered =
      "Requirement R1 not covered by a test.";
  constexpr std::string_view kNever = "Requirement R2 not covered by a test.";
  World world;
  world.add("file:///w/a.req",
            "req R1 \"covered later\"\nreq R2 \"never covered\"\n");
  world.build();
  CHECK(count(world.said("file:///w/a.req"), kUncovered) == 1);
  CHECK(count(world.said("file:///w/a.req"), kNever) == 1);

  world.add("file:///w/a.tst", "tst T1 tests R1\n");
  cursiv::Document* const test = world.opened.back().get();
  world.shared.documentBuilder->build(std::span(&test, 1), cursiv::kNoCancel);
  const std::shared_ptr<cursiv::Document> requirements =
      world.shared.documents->getDocument("file:///w/a.req");
  CHECK(requirements->state.load() == cursiv::DocumentState::Validated);
  CHECK(count(world.said("file:///w/a.req"), kUncovered) == 0);
  CHECK(count(world.said("file:///w/a.req"), kNever) == 1);
}

// The summary the shipped pair becomes, whole and byte for byte: generated
// output rarely changes, and a change anywhere in it is one to read.
void the_shipped_pair_generates_its_golden_summary() {
  const std::filesystem::path root(CURSIV_EXAMPLE_DIR);
  World world;
  world.add("file:///requirements.req",
            ct::readFile((root / "example" / "requirements.req").string()));
  world.add("file:///tests.tst",
            ct::readFile((root / "example" / "tests.tst").string()));
  world.build();
  const auto* const model = cursiv::ast_cast<const req::ast::RequirementModel>(
      world.opened[0]->parseResult.value);
  const auto* const tests = cursiv::ast_cast<const req::ast::TestModel>(
      world.opened[1]->parseResult.value);
  CHECK(model != nullptr && tests != nullptr);
  if (model == nullptr || tests == nullptr) return;
  const req::ast::TestModel* const testModels[] = {tests};
  // The golden file spells the sources as a POSIX host does; each host writes
  // its own path for them.
  std::string expected =
      ct::readFile((root / "tests" / "golden" / "requirements.html").string());
  for (const std::string_view uri :
       {"file:///requirements.req", "file:///tests.tst"}) {
    const std::string posix(uri.substr(std::string_view("file://").size()));
    const std::string native =
        cursiv::fileUriToPath(uri).value_or(std::string(uri));
    for (std::size_t at = expected.find(posix); at != std::string::npos;
         at = expected.find(posix, at + native.size()))
      expected.replace(at, posix.size(), native);
  }
  CHECK(req::generate_summary_file_html_content(*model, testModels)
        == expected);
}

// A `testfile` clause is spaced whenever it is written, in either case of
// its keyword, and also when its string is empty.
void a_testfile_clause_is_spaced_even_when_empty() {
  const req::RequirementsLanguage editor = req::create_lsp_services();
  for (const std::string_view file : {"\"t.tst\"", "\"\""})
    for (const std::string_view keyword : {"testfile", "TESTFILE"}) {
      const std::string clause(keyword);
      ct::expectFormatting(
          editor.tests, {.before = "tst T1   " + clause + "="
                                   + std::string(file) + "   tests R1\n",
                         .after = "tst T1 " + clause + " = " + std::string(file)
                                  + " tests R1\n"});
    }
}

}  // namespace

int main() {
  cursiv::test::countExpectations();
  a_requirement_says_what_it_lacks();
  an_uncovered_requirement_is_the_workspace_speaking();
  a_test_says_what_it_lacks();
  a_covered_and_numbered_pair_says_nothing();
  coverage_follows_the_tests_that_change();
  coverage_follows_a_requirements_only_update();
  coverage_follows_a_test_retargeted_to_a_homonym();
  coverage_follows_a_test_built_later();
  the_shipped_pair_generates_its_golden_summary();
  a_testfile_clause_is_spaced_even_when_empty();
  return cursiv::test::report("requirements_grammar_test");
}
