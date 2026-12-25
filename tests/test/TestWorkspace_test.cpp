#include "cursiv/TestWorkspace.hpp"

#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "cursiv/AstAssertions.hpp"
#include "cursiv/Check.hpp"
#include "cursiv/ExpectDiagnosticOptions.hpp"
#include "cursiv/ParseHelper.hpp"
#include "cursiv/navigation/DeclarationProvider.hpp"
#include "cursiv/navigation/ImplementationProvider.hpp"
#include "cursiv/navigation/RenameProvider.hpp"
#include "cursiv/navigation/TypeDefinitionProvider.hpp"
#include "cursiv/protocol/Types.hpp"
#include "cursiv/semantic/InlayHintProvider.hpp"
#include "cursiv/text/Position.hpp"
#include "cursiv/text/Range.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/validation/Diagnostic.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/Documents.hpp"
#include "support/ModuleWorld.hpp"
#include "support/TestHelpers.hpp"
#include "support/Throws.hpp"
#include "workspace/core/WorkspaceGrammar.hpp"
#include "workspace/core/ast.hpp"

namespace lsp = cursiv::lsp;

namespace ct = cursiv::test;

namespace {

using support::as_document_changes;
using support::passes;
using World = support::ModuleWorld;

constexpr std::string_view kTypes = "file:///w/types.ws",
                           kUsage = "file:///w/usage.ws",
                           kOther = "file:///w/other.ws";

// A datatype and two files that name it.
struct ThreeFiles : World {
  ct::TestWorkspace files{shared};
  std::vector<std::shared_ptr<cursiv::Document>> documents =
      files.parse({{kUsage, "entity É { f: <|def><|refs:String|> }\n"},
                   {kOther, "entity G { y: <|refs:String|> }\n"},
                   {kTypes, "datatype <|refs><|rename><|def:String|>\n"}},
                  cursiv::kNoCancel);

  [[nodiscard]] std::string_view text(std::size_t i) const {
    return documents[i]->textDocument().getText();
  }
  [[nodiscard]] bool definition_is_found() const {
    return passes(
        [&] { files.expectDefinition(kUsage, "def", cursiv::kNoCancel); });
  }
  [[nodiscard]] bool references_are_found(bool declaration = false) const {
    return passes([&] {
      files.expectReferences(kTypes, "refs", cursiv::kNoCancel, declaration);
    });
  }
};

void a_label_names_the_targets_of_a_query() {
  const ThreeFiles world;
  CHECK(world.documents.size() == 3 && world.documents[0]->uri == kUsage);
  ct::expectNoIssues(*world.documents[0],
                     {.severity = cursiv::DiagnosticSeverity::Error});
  CHECK(world.definition_is_found());
  CHECK(world.references_are_found());
  CHECK(!world.references_are_found(true));
  CHECK(!passes([&] {
    world.files.expectDefinition(kUsage, "unknown", cursiv::kNoCancel);
  }));
  CHECK(!passes([&] { (void)world.files.at(kTypes).range("absent"); }));
}

void a_full_definition_is_the_whole_declaration() {
  World world;
  ct::TestWorkspace files(world.shared);
  files.parse({{kTypes, "<|full:datatype Unique|>\n"},
               {kUsage, "entity Read { f: <|full>Unique }"}},
              cursiv::kNoCancel);
  for (const bool full : {true, false})
    CHECK(passes([&] {
            files.expectDefinition(kUsage, "full", cursiv::kNoCancel, full);
          }) == full);
}

void a_marked_place_finds_its_node_and_its_reference() {
  const ThreeFiles world;
  const auto& file = world.files.at(kUsage);
  CHECK(file.lspRange("refs").start.character == 14);
  using Ref = cursiv::reference<ws::ast::Type>;
  const auto* ref = ct::findReference<ws::Workspace, Ref>(
      *file.document, "String", file.range("refs"));
  CHECK(ref != nullptr);
  CHECK(ref->target() ==
        ct::findNode<ws::ast::DataType>(*world.documents[2], "String"));
  CHECK(ct::findNode<ws::ast::Feature>(*file.document, {},
                                       file.range("refs").begin) != nullptr);
  CHECK(ct::findNode<ws::ast::DataType>(*file.document) == nullptr);
}

// A rename whose last file names the version it was computed from.
struct VersionedRename final : cursiv::RenameProvider {
  std::unique_ptr<const cursiv::RenameProvider> inner;
  int version = 0;
  std::optional<cursiv::Range> prepareRename(
      const cursiv::Document& d, cursiv::Position p,
      const cursiv::CancellationToken& token) const override {
    return inner->prepareRename(d, p, token);
  }
  std::optional<lsp::WorkspaceEdit> rename(
      const cursiv::Document& d, cursiv::Position p, std::string_view name,
      const cursiv::CancellationToken& token) const override {
    auto edit = inner->rename(d, p, name, token);
    if (edit) {
      as_document_changes(*edit);
      std::get<lsp::TextDocumentEdit>(edit->documentChanges->back())
          .textDocument.version = version;
    }
    return edit;
  }
};

void a_rename_rewrites_the_files_and_moves_their_markers() {
  ThreeFiles world;
  const auto rename = [&](std::string_view name) {
    return passes(
        [&] { world.files.rename(kTypes, "rename", name, cursiv::kNoCancel); });
  };
  auto provider = std::make_unique<VersionedRename>();
  auto& versioned = *provider;
  versioned.inner = std::move(world.language.renameProvider);
  world.language.renameProvider = std::move(provider);
  versioned.version = -1;
  CHECK(!rename("LongerName"));
  CHECK(world.documents[0]->textDocument().version() == 0);
  CHECK(world.documents[2]->textDocument().version() == 0);
  versioned.version = 0;
  CHECK(rename("LongerName"));
  CHECK(world.text(0) == "entity É { f: LongerName }\n");
  CHECK(world.text(1) == "entity G { y: LongerName }\n");
  CHECK(world.text(2) == "datatype LongerName\n");
  CHECK(!world.documents[0]->hasLinkingErrors());
  CHECK(world.definition_is_found() && world.references_are_found());

  world.language.renameProvider = std::move(versioned.inner);
  CHECK(rename("Y"));
  CHECK(world.text(1) == "entity G { y: Y }\n");
  CHECK(world.definition_is_found());
}

void a_file_parsed_again_takes_its_new_text() {
  ThreeFiles world;
  const auto before = world.documents[2];
  const auto now = world.files.parse(
      {{kTypes, "datatype Text datatype <|refs><|def:String|>\n"},
       {"file:///w/new.ws", "entity N { t: Text s: <|refs:String|> }\n"}},
      cursiv::kNoCancel);
  CHECK(now[0] == before && now[0]->textDocument().version() == 1);
  CHECK(!now[1]->hasLinkingErrors());
  CHECK(world.definition_is_found() && world.references_are_found());

  world.files.parse({{kTypes, "datatype Text\n"}}, cursiv::kNoCancel);
  CHECK(world.documents[0]->hasLinkingErrors());
  CHECK(!passes([&] {
    world.files.parse({{kTypes, "datatype A"}, {kTypes, "datatype B"}},
                      cursiv::kNoCancel);
  }));
  CHECK(world.text(2) == "datatype Text\n");
}

void a_fixture_removes_only_its_own_files() {
  ThreeFiles world;
  const auto& store = *world.shared.documents;
  const auto outside = ct::parseDocument(world.language, "datatype Outside\n");
  CHECK(support::throws<cursiv::DocumentStoreError>([&] {
    world.files.parse({{"file:///w/added.ws", "datatype New"},
                       {outside->uri, "datatype Duplicate"}},
                      cursiv::kNoCancel);
  }));
  cursiv::CancellationTokenSource stop;
  stop.request_stop();
  CHECK(support::throws<cursiv::OperationCancelled>([&] {
    world.files.parse({{"file:///w/added.ws", "datatype X"}}, stop.get_token());
  }));
  CHECK(!store.hasDocument("file:///w/added.ws"));

  world.files.clear();
  CHECK(store.all().size() == 1 && store.getDocument(outside->uri) == outside);
}

void marked_editor_requests_reach_their_providers() {
  World world;
  ct::TestWorkspace fixture(world.shared);
  constexpr auto use = "file:///w/use.ws", targets = "file:///w/targets.ws";
  fixture.parse(
      {{use, "entity É { f: <|decl><|impl><|type><|hint:A|> }<|none>"},
       {targets,
        "datatype <|decl:A|>\n<|impl:datatype B|>\ndatatype <|type:C|>"}},
      cursiv::kNoCancel);
  CHECK(!passes(
      [&] { fixture.expectDeclaration(use, "none", cursiv::kNoCancel); }));
  struct Destinations final : cursiv::DeclarationProvider,
                              cursiv::ImplementationProvider,
                              cursiv::TypeDefinitionProvider {
    using Links = std::vector<lsp::LocationLink>;
    static Links link(cursiv::Position position, std::uint32_t line,
                      const cursiv::CancellationToken& token) {
      cursiv::throwIfCancelled(token);
      if (position.line != 0 || position.character != 14) return {};
      return {{.targetUri = "file:///w/targets.ws",
               .targetRange = {{line, 0}, {line, 10}},
               .targetSelectionRange = {{line, 9}, {line, 10}}}};
    }
    Links getDeclaration(
        const cursiv::Document&, cursiv::Position p,
        const cursiv::CancellationToken& token) const override {
      return link(p, 0, token);
    }
    Links getImplementation(
        const cursiv::Document&, cursiv::Position p,
        const cursiv::CancellationToken& token) const override {
      return link(p, 1, token);
    }
    Links getTypeDefinition(
        const cursiv::Document&, cursiv::Position p,
        const cursiv::CancellationToken& token) const override {
      return link(p, 2, token);
    }
  };
  world.language.declarationProvider = std::make_unique<Destinations>();
  world.language.implementationProvider = std::make_unique<Destinations>();
  world.language.typeDefinitionProvider = std::make_unique<Destinations>();
  fixture.expectDeclaration(use, "decl", cursiv::kNoCancel);
  fixture.expectImplementation(use, "impl", cursiv::kNoCancel, true);
  fixture.expectTypeDefinition(use, "type", cursiv::kNoCancel);
  fixture.expectTypeDefinition(use, "none", cursiv::kNoCancel);
  CHECK(!passes(
      [&] { fixture.expectDeclaration(use, "type", cursiv::kNoCancel); }));
  CHECK(!passes(
      [&] { fixture.expectImplementation(use, "impl", cursiv::kNoCancel); }));

  struct Hints final : cursiv::InlayHintProvider {
    std::vector<lsp::InlayHint> getInlayHints(
        const cursiv::Document& doc, cursiv::Range range,
        const cursiv::CancellationToken& token) const override {
      cursiv::throwIfCancelled(token);
      return {{.position = range.end,
               .label = std::string(
                   doc.textDocument().getText(range, cursiv::kNoCancel))}};
    }
  };
  const auto& file = fixture.at(use);
  CHECK(!passes([&] { (void)file.inlayHints("hint", cursiv::kNoCancel); }));
  world.language.inlayHintProvider = std::make_unique<Hints>();
  const auto hints = file.inlayHints("hint", cursiv::kNoCancel);
  CHECK(hints.size() == 1 && hints.front().position.character == 15 &&
        std::get<std::string>(hints.front().label) == "A");
  cursiv::CancellationTokenSource stop;
  stop.request_stop();
  CHECK(support::throws<cursiv::OperationCancelled>(
      [&] { (void)file.inlayHints("hint", stop.get_token()); }));
  fixture.clear();
}

}  // namespace

int main() {
  marked_editor_requests_reach_their_providers();
  a_label_names_the_targets_of_a_query();
  a_full_definition_is_the_whole_declaration();
  a_marked_place_finds_its_node_and_its_reference();
  a_rename_rewrites_the_files_and_moves_their_markers();
  a_file_parsed_again_takes_its_new_text();
  a_fixture_removes_only_its_own_files();
  return cursiv::test::report("TestWorkspace_test");
}
