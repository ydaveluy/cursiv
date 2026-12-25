// The domain model's three checks, each reporting and each silent: the naming
// rule over the whole `Type` family (one message for a datatype and an entity)
// and the cycle in `extends`, which can run through several documents. Then the
// Java it generates, its completions and its renames.

#include <algorithm>
#include <cstddef>
#include <filesystem>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "World.hpp"
#include "cursiv/Check.hpp"
#include "cursiv/ExpectDiagnosticOptions.hpp"
#include "cursiv/ParseHelper.hpp"
#include "cursiv/ValidationResult.hpp"
#include "cursiv/grammar/NextFeature.hpp"
#include "cursiv/navigation/RenameProvider.hpp"
#include "cursiv/parser/Parser.hpp"
#include "cursiv/rpc/RequestError.hpp"
#include "cursiv/syntax-tree/ParseResult.hpp"
#include "cursiv/text/TextOffset.hpp"
#include "cursiv/workspace/Document.hpp"
#include "domainmodel/Generator.hpp"
#include "domainmodel/LspModule.hpp"
#include "domainmodel/generated/DomainModel/Module.hpp"

namespace {

namespace ct = cursiv::test;
using namespace support;

constexpr std::string_view kCapital = "Type name should start with a capital.";

// The span a finding must cover, as the filter every check below states it in.
ct::ExpectDiagnosticOptionsWithoutContent at(std::size_t offset,
                                             std::size_t length) {
  return {.offset = static_cast<cursiv::TextOffset>(offset),
          .length = static_cast<cursiv::TextOffset>(length)};
}

void a_lowercase_entity_is_a_warning_on_its_name() {
  const World world;
  const std::string text = "entity blog {\n}\n";
  ct::expectWarning(world.validate(text), kCapital, at(text.find("blog"), 4));
}

// The second method, and the same message: the rule is over `Type`, not over
// one of its leaves.
void a_lowercase_datatype_says_the_same_sentence() {
  const World world;
  const std::string text = "datatype string\n";
  ct::expectWarning(world.validate(text), kCapital, at(text.find("string"), 6));
}

void capitalised_names_say_nothing() {
  const World world;
  ct::expectNoIssues(
      world.validate("datatype String\n"
                     "entity Blog {\n"
                     "  title: String\n"
                     "}\n"));
}

void an_entity_extending_itself_is_an_error() {
  const World world;
  const std::string text = "entity A extends A {\n}\n";
  ct::expectError(world.validate(text), kCycle, at(text.rfind('A'), 1));
}

void a_cycle_through_a_third_entity_is_an_error_on_each_level() {
  const World world;
  const ct::ValidationResult said = world.validate(
      "entity A extends B {\n}\n"
      "entity B extends C {\n}\n"
      "entity C extends B {\n}\n");
  CHECK(count(said, kCycle) == 3);
}

void a_chain_that_ends_says_nothing() {
  const World world;
  ct::expectNoIssues(
      world.validate("entity A {\n}\n"
                     "entity B extends A {\n}\n"
                     "entity C extends B {\n}\n"));
}

// The walk crosses documents, so an edit in one changes the answer in the
// other: after the edit, both report what a fresh build reports.
void a_cycle_closed_in_another_document_is_an_error_in_both() {
  Disk disk;
  disk.write({{std::string(kA), "entity A extends B {\n}\n"},
              {std::string(kB), "entity B {\n}\n"}});
  CHECK(disk.cycles(kA) == 0);
  CHECK(disk.cycles(kB) == 0);
  disk.write({{std::string(kB), "entity B extends A {\n}\n"}});
  CHECK(disk.cycles(kA) == 1);
  CHECK(disk.cycles(kB) == 1);
}

// Both branches leading into the loop change with C, including the branch
// that joins B directly. The separate chain stays valid.
void a_cycle_through_an_untouched_document_is_an_error() {
  Disk disk;
  disk.write(
      {{std::string(kA),
        "entity Left extends A {} entity Right extends B {}\n"
        "entity A extends B {} entity Valid extends Base {} entity Base {}"},
       {std::string(kB), "entity B extends C {\n}\n"},
       {std::string(kC), "entity C {\n}\n"}});
  CHECK(disk.cycles(kA) == 0);
  CHECK(disk.cycles(kB) == 0);
  CHECK(disk.cycles(kC) == 0);
  disk.write({{std::string(kC),
               "entity C extends A {\n}\n"
               "entity E extends C {\n}\n"}});
  CHECK(disk.cycles(kA) == 3);
  CHECK(disk.cycles(kB) == 1);
  CHECK(disk.cycles(kC) == 2);
  disk.write({{std::string(kC), "entity C {\n}\n"}});
  CHECK(disk.cycles(kA) == 0);
  CHECK(disk.cycles(kB) == 0);
  CHECK(disk.cycles(kC) == 0);
}

// A loop closed two documents away: `a` names only `b`, and the edit is in
// `c`, which `b` names.
void a_cycle_closed_two_documents_away_is_an_error_at_the_start() {
  Disk disk;
  disk.write({{std::string(kA), "entity A extends B {\n}\n"},
              {std::string(kB), "entity B extends C {\n}\n"},
              {std::string(kC), "entity C {\n}\n"}});
  CHECK(disk.cycles(kA) == 0);
  disk.write({{std::string(kC), "entity C extends C {\n}\n"}});
  CHECK(disk.cycles(kA) == 1);
  CHECK(disk.cycles(kB) == 1);
  CHECK(disk.cycles(kC) == 1);
}

// Every file under `root`, by its path below it.
std::map<std::string, std::string> tree_of(const std::filesystem::path& root) {
  std::map<std::string, std::string> files;
  for (const auto& entry : std::filesystem::recursive_directory_iterator(root))
    if (entry.is_regular_file())
      files[std::filesystem::relative(entry.path(), root).generic_string()] =
          ct::readFile(entry.path().string());
  return files;
}

// The Java each model becomes, byte for byte. The second model names its
// types in another case than their declarations, which Java would refuse.
void models_generate_their_golden_java() {
  const std::filesystem::path root(CURSIV_EXAMPLE_DIR);
  const std::filesystem::path out =
      std::filesystem::path(CURSIV_TEST_SCRATCH_DIR) / "generated";
  const std::pair<std::string, std::string> models[] = {
      {"blog", ct::readFile((root / "example" / "blog.dmodel").string())},
      {"cased",
       "datatype String\n"
       "package p {\n"
       "    entity E {\n"
       "        name: STRING\n"
       "    }\n"
       "}\n"
       "entity F extends P.e {\n"
       "    e: P.E\n"
       "}\n"}};
  for (const auto& [name, text] : models) {
    const World world;
    const ct::ValidationResult said = world.validate(text);
    const auto* const model = cursiv::ast_cast<const dm::ast::DomainModel>(
        said.document->parseResult.value);
    CHECK(model != nullptr);
    if (model == nullptr) continue;
    std::filesystem::remove_all(out);
    (void)dm::generate_java(*model, name + ".dmodel", out.string());
    CHECK(tree_of(out / name) == tree_of(root / "tests" / "golden" / name));
  }
  std::filesystem::remove_all(out);
}

}  // namespace

// A token that opens an element names the member it fills, `elements`, since
// every rule that holds elements uses that one name.
void a_token_that_opens_an_element_names_the_member_it_fills() {
  const std::unique_ptr<cursiv::Parser> engine =
      dm::generated::DomainModel::createParser();
  const std::string src = "datatype String\n";
  const cursiv::ParseResult r = engine->parse(src, cursiv::kNoCancel);
  std::vector<cursiv::NextFeature> out;
  const auto at = static_cast<cursiv::TextOffset>(src.size());
  engine->nextFeaturesAt(r.cst(), at, at, out, cursiv::kNoCancel);
  CHECK(!out.empty());
  std::size_t named = 0, opens = 0;
  for (const cursiv::NextFeature& f : out) {
    const bool opener = std::ranges::any_of(
        engine->getGrammar().terminalSpellings(f.feature),
        [](std::string_view text) {
          return text == "entity" || text == "datatype" || text == "package";
        });
    opens += opener ? 1u : 0u;
    if (opener) CHECK(f.propertyName() == "elements");
    named += !f.property ? 0u : 1u;
  }
  CHECK(opens == 3);
  // ...and a token that closes one opens nothing, so it names nothing.
  CHECK(named == opens);
}

void renaming_a_package_preserves_the_gaps_in_each_name() {
  const auto services = dm::create_lsp_services();
  const auto document = ct::parseDocument(
      services.language,
      "package outer { package lib  . /* note */ core { datatype Unit } }\n"
      "entity Use { f : outer.lib /* left */ .  core.Unit }\n");
  const auto& provider = *services.language.renameProvider;
  for (const auto* name : {"units.base", "units  . /* note */ base"}) {
    const auto edit =
        provider.rename(*document, {0, 24}, name, cursiv::kNoCancel);
    CHECK(edit && edit->changes && edit->changes->size() == 1);
    if (!edit || !edit->changes || edit->changes->empty()) return;
    const auto& changes = edit->changes->begin()->second;
    CHECK(changes.size() == 2);
    if (changes.size() != 2) return;
    CHECK(changes[0].newText == "units  . /* note */ base");
    CHECK(changes[1].newText == "outer.units /* left */ .  base.Unit");
  }
  const auto refusal = [&](std::string_view name) -> std::string {
    try {
      (void)provider.rename(*document, {0, 24}, name, cursiv::kNoCancel);
    } catch (const cursiv::RequestError& refused) {
      return refused.what();
    }
    return {};
  };
  CHECK(refusal("units") == "a shorter name would drop a comment");
  CHECK(refusal("units base").starts_with("cannot rename to 'units base'"));
  const auto simple =
      ct::parseDocument(services.language, "package lib . core {}");
  const auto edit =
      provider.rename(*simple, {0, 8}, "units", cursiv::kNoCancel);
  CHECK(edit && edit->changes && edit->changes->size() == 1
        && edit->changes->begin()->second.size() == 1
        && edit->changes->begin()->second.front().newText == "units");
}

int main() {
  cursiv::test::countExpectations();
  a_lowercase_entity_is_a_warning_on_its_name();
  a_lowercase_datatype_says_the_same_sentence();
  capitalised_names_say_nothing();
  an_entity_extending_itself_is_an_error();
  a_cycle_through_a_third_entity_is_an_error_on_each_level();
  a_chain_that_ends_says_nothing();
  a_cycle_closed_in_another_document_is_an_error_in_both();
  a_cycle_through_an_untouched_document_is_an_error();
  a_cycle_closed_two_documents_away_is_an_error_at_the_start();
  models_generate_their_golden_java();
  renaming_a_package_preserves_the_gaps_in_each_name();
  a_token_that_opens_an_element_names_the_member_it_fills();
  return cursiv::test::report("domainmodel_grammar_test");
}
