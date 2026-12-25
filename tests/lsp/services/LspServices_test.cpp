// The language services on the DocG language, which declares no reference.

#include "cursiv/services/LspServices.hpp"

#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "cursiv/Check.hpp"
#include "cursiv/protocol/Types.hpp"
#include "cursiv/services/CoreServices.hpp"
#include "cursiv/services/ExecuteCommandHandler.hpp"
#include "cursiv/services/SharedCoreServices.hpp"
#include "cursiv/services/SharedLspServices.hpp"
#include "cursiv/syntax-tree/AstReflection.hpp"
#include "cursiv/validation/ValidationAcceptor.hpp"
#include "cursiv/validation/ValidationRegistry.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/Documents.hpp"
#include "docg/generated/DocG/Module.hpp"
#include "support/Editor.hpp"
#include "support/OffersEveryKeyword.hpp"
#include "support/SessionClient.hpp"
#include "support/World.hpp"

namespace lsp = cursiv::lsp;
namespace {

using support::locations;
using support::on;

struct World : support::World<cursiv::SharedLspServices> {
  cursiv::LspServices* doc = &support::add_language<cursiv::LspServices>(
      shared, {"doc", {".doc"}, {}}, fdoc::generated::DocG::createParser(),
      fdoc::generated::DocG::createAstReflection());
};

// An opened object offers its closer and not the value openers, which belong
// one position further in; past the object, the array around it offers its own.
void the_state_names_exactly_what_may_be_written() {
  const World world;
  world.doc->completionProvider =
      std::make_unique<support::OffersEveryKeyword>(*world.doc);
  lsp::CompletionList list = support::offered(*world.doc, R"({<|>"a":1})");
  CHECK(cursiv::test::offers(list, "}"));
  CHECK(!cursiv::test::offers(list, "{"));
  CHECK(!cursiv::test::offers(list, "["));
  list = support::offered(*world.doc, R"([1,2,3,{"a":"b"}<|>,false])");
  CHECK(!cursiv::test::offers(list, "}"));
  CHECK(cursiv::test::offers(list, "]"));
}

// A language with no optional provider still has every required service.
void a_language_with_no_provider_misses_no_slot() {
  cursiv::SharedLspServices shared;
  cursiv::installDefaultSharedLspServices(shared);
  cursiv::LspServices language(shared);
  language.languageMetaData = {"doc", {".doc"}, {}};
  language.parser = fdoc::generated::DocG::createParser();
  language.astReflection = fdoc::generated::DocG::createAstReflection();
  cursiv::installDefaultCoreServices(language);
  CHECK(language.hoverProvider == nullptr);
  CHECK(language.firstMissingService().empty());
}

// A grammar that declares no reference keeps no reference tables: every
// member answers as no reference, and no lookup finds one.
void a_grammar_without_references_answers_none() {
  const std::unique_ptr<cursiv::AstReflection> made =
      fdoc::generated::DocG::createAstReflection();
  std::size_t fields = 0;
  for (const auto* type : made->getAllTypes()) {
    for (const auto& property : made->getTypeMetaData(type).properties) {
      ++fields;
      CHECK(!property->isReference());
      CHECK(made->referenceProperty(type, property->name) == nullptr);
    }
  }
  CHECK(fields != 0);
}

void a_declaration_in_a_reference_free_grammar_has_a_definition() {
  World world;
  const auto* document = world.built("file:///w/a.doc", R"({"member":1})");
  CHECK(document->parseResult.references == nullptr);
  support::SessionClient client(world.shared);
  (void)client.initialize();
  const auto params = on<lsp::DefinitionParams>(document->uri, {0, 4});
  const auto found = locations(client.ask<lsp::DefinitionRequest>(params));
  CHECK(found.size() == 1 && found.front().uri == params.textDocument.uri &&
        found.front().range.start.character == 1 &&
        found.front().range.end.character == 9);
}

}  // namespace

int main() {
  cursiv::test::countExpectations();
  a_language_with_no_provider_misses_no_slot();
  a_grammar_without_references_answers_none();
  a_declaration_in_a_reference_free_grammar_has_a_definition();
  the_state_names_exactly_what_may_be_written();
  return cursiv::test::report("LspServices_test");
}
