
#include "cursiv/ParseHelper.hpp"

#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "cursiv/Check.hpp"
#include "cursiv/ExpectationError.hpp"
#include "cursiv/ValidationHelper.hpp"
#include "cursiv/parser/Parser.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/Documents.hpp"
#include "support/ModuleWorld.hpp"
#include "support/TestHelpers.hpp"
#include "support/WorkspaceModule.hpp"
#include "support/World.hpp"
#include "support/WrongParser.hpp"
#include "workspace/core/ast.hpp"

namespace ct = cursiv::test;

namespace {

using support::kFixed;
using support::kModel;
using support::passes;
using World = support::ModuleWorld;

// A helper-built document is in the store, named after the counter, and the
// sweep takes it back out.
void a_parsed_document_joins_and_leaves_the_workspace() {
  World world;
  const std::shared_ptr<cursiv::Document> first =
      ct::parseHelper(world.language, std::string(kModel));
  CHECK(first->uri.ends_with(".ws"));
  CHECK(world.shared.documents->hasDocument(first->uri));
  CHECK(first->hasAst());

  // A second text does not collide with the first.
  const std::shared_ptr<cursiv::Document> second =
      ct::parseDocument(world.language, "datatype Int\n");
  CHECK(second->uri != first->uri);
  CHECK(world.shared.documents->all().size() == 2);

  // ...and a named URI is honoured.
  ct::ParseHelperOptions named;
  named.documentUri = "file:///w/named.ws";
  const std::shared_ptr<cursiv::Document> third =
      ct::parseHelper(world.language, "datatype Bool\n", named);
  CHECK(third->uri == "file:///w/named.ws");

  const std::shared_ptr<cursiv::Document> one[] = {third};
  ct::clearDocuments(world.shared, one);
  CHECK(!world.shared.documents->hasDocument("file:///w/named.ws"));
  CHECK(world.shared.documents->all().size() == 2);

  // An empty list names no document; no list means every one.
  ct::clearDocuments(world.shared,
                     std::vector<std::shared_ptr<cursiv::Document>>{});
  CHECK(world.shared.documents->all().size() == 2);
  ct::clearDocuments(world.language);
  CHECK(world.shared.documents->all().empty());

  ct::ValidationHelperOptions reused;
  reused.documentUri = named.documentUri;
  auto old = ct::validationHelper(world.language, "datatype Old\n", reused);
  ct::clearDocuments(world.shared);
  auto current = ct::parseDocument(world.language, "datatype New\n", named);
  old.dispose();
  CHECK(world.shared.documents->getDocument(current->uri) == current);
}

// A helper-built document is the given language's, though a later one claims
// its extension; an extension written without its dot still names the file.
void a_parsed_document_is_the_given_languages() {
  World world;
  cursiv::CoreServices& other = support::add_language<cursiv::CoreServices>(
      world.shared, {"other", {"ws"}, {}}, support::create_workspace_parser(),
      support::create_workspace_reflection());
  const std::shared_ptr<cursiv::Document> mine =
      ct::parseHelper(world.language, "datatype Int\n");
  CHECK(mine->language == &world.language);
  const std::shared_ptr<cursiv::Document> theirs =
      ct::parseHelper(other, "datatype Int\n");
  CHECK(theirs->language == &other && theirs->uri.ends_with(".ws"));
  ct::clearDocuments(world.language);
}

// A text that needs a repair fails, and the failure says where and why.
void a_clean_parse_has_nothing_to_say() {
  World world;
  const cursiv::Parser& parser = *world.language.parser;
  CHECK(passes([&] {
    const auto result = ct::expectCleanParse(parser, kFixed);
    CHECK(result.valueAs<ws::ast::Workspace>() != nullptr);
  }));
  const auto said = [](const cursiv::Parser& read, std::string_view text) {
    try {
      ct::expectCleanParse(read, text, "broken.ws");
    } catch (const ct::ExpectationError& failure) {
      return std::string(failure.what());
    }
    return std::string();
  };
  const std::string twice = said(parser,
                                 "datatype String\nentity A { x  String }\n"
                                 "entity B { x  String }\n");
  CHECK(twice.find("offset 28..28: ") != std::string::npos);
  CHECK(twice.find("\noffset 51..51: ") != std::string::npos);
  CHECK(twice.find("':'") != std::string::npos);
  CHECK(twice.find("ParseHelper_test.cpp") != std::string::npos);
  CHECK(twice.find("broken.ws") != std::string::npos);
  const support::WrongParser refuses(
      parser, [](std::string_view) { return std::nullopt; });
  CHECK(said(refuses, kFixed).find("a text without an AST") !=
        std::string::npos);
}

}  // namespace

int main() {
  a_parsed_document_joins_and_leaves_the_workspace();
  a_parsed_document_is_the_given_languages();
  a_clean_parse_has_nothing_to_say();
  return cursiv::test::report("ParseHelper_test");
}
