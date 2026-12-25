#include <initializer_list>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "cursiv/Check.hpp"
#include "cursiv/ExpectedHover.hpp"
#include "cursiv/ExpectedSymbols.hpp"
#include "cursiv/ExpectedWorkspaceSymbols.hpp"
#include "cursiv/TestWorkspace.hpp"
#include "cursiv/navigation/ReferencesProvider.hpp"
#include "cursiv/protocol/Types.hpp"
#include "cursiv/references/References.hpp"
#include "cursiv/syntax-tree/AstNode.hpp"
#include "cursiv/text/Position.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/workspace/Document.hpp"
#include "support/ModuleWorld.hpp"
#include "support/UnplacedNames.hpp"

namespace lsp = cursiv::lsp;

namespace {

namespace ct = cursiv::test;

using support::ModuleWorld;

struct World : ModuleWorld {
  [[nodiscard]] std::vector<lsp::Location> at(const cursiv::Document& document,
                                              std::uint32_t line,
                                              std::uint32_t character,
                                              bool includeDeclaration) const {
    return services.language.referencesProvider->findReferences(
        document, cursiv::Position{line, character}, includeDeclaration,
        cursiv::kNoCancel);
  }
};

//  0         1         2
//  012345678901234567890123
constexpr std::string_view kLib = "datatype String\n";
constexpr std::string_view kUse =
    "entity E { f : String }\n"
    "entity F { g : String }\n";

[[nodiscard]] bool names(const lsp::Location& location, std::string_view uri,
                         std::uint32_t line, std::uint32_t from,
                         std::uint32_t to) {
  return location.uri == uri && location.range.start.line == line &&
         location.range.start.character == from &&
         location.range.end.line == line && location.range.end.character == to;
}

// The declaring document first, then each referencing one, each by offset,
// whichever document asked.
void the_answer_crosses_documents_in_reading_order() {
  const World world;
  const std::vector<cursiv::Document*> documents =
      world.built({{"file:///w/a.ws", std::string(kLib)},
                   {"file:///w/b.ws", std::string(kUse)}});

  const std::vector<lsp::Location> fromDeclaration =
      world.at(*documents[0], 0, 10, true);
  const std::vector<lsp::Location> fromReference =
      world.at(*documents[1], 1, 16, true);
  for (const std::vector<lsp::Location>* found :
       {&fromDeclaration, &fromReference}) {
    CHECK(found->size() == 3);
    if (found->size() != 3) continue;
    CHECK(names((*found)[0], "file:///w/a.ws", 0, 9, 15));
    CHECK(names((*found)[1], "file:///w/b.ws", 0, 15, 21));
    CHECK(names((*found)[2], "file:///w/b.ws", 1, 15, 21));
  }
}

// Without `includeDeclaration`, only the referencing sites, even when asked
// from the declaration's own name.
void the_declaration_joins_only_when_asked() {
  const World world;
  ct::TestWorkspace fixture(world.shared);
  fixture.parse({{"file:///w/a.ws", "datatype S<|name>tring\n"},
                 {"file:///w/b.ws",
                  "entity E { f : <|name:String|> }\n"
                  "entity F { g : <|name:String|> }\n"}},
                cursiv::kNoCancel);
  fixture.expectReferences("file:///w/a.ws", "name", cursiv::kNoCancel);
}

void reference_columns_follow_utf16_across_lines() {
  const World world;
  const auto docs =
      world.built({{"file:///w/a.ws",
                    "datatype T\r\nentity E { a: /*😀*/ T b: T\r\n c: T }\n"}});
  const auto found = world.at(*docs[0], 0, 9, false);
  CHECK(found.size() == 3);
  if (found.size() != 3) return;
  CHECK(names(found[0], "file:///w/a.ws", 1, 21, 22));
  CHECK(names(found[1], "file:///w/a.ws", 1, 26, 27));
  CHECK(names(found[2], "file:///w/a.ws", 2, 4, 5));
}

void distinct_ranges_at_one_start_are_preserved() {
  World world;
  const auto documents = world.built({{"file:///w/a.ws", std::string(kLib)}});
  const auto declaration = world.services.language.references->findDeclarations(
      *documents[0], 10, cursiv::kNoCancel);
  CHECK(declaration.targets.size() == 1);
  if (declaration.targets.size() != 1) return;
  struct SharedStartReferences final : cursiv::References {
    cursiv::Declaration declaration;
    cursiv::DocumentId document;
    SharedStartReferences(cursiv::Declaration selected,
                          cursiv::DocumentId source)
        : declaration(std::move(selected)), document(source) {}
    cursiv::Declaration findDeclarations(
        const cursiv::Document&, cursiv::TextOffset,
        const cursiv::CancellationToken&) const override {
      return declaration;
    }
    std::vector<cursiv::ReferenceDescription> findReferences(
        std::span<const cursiv::AstNode* const>,
        const cursiv::FindReferencesOptions&,
        const cursiv::CancellationToken&) const override {
      return {
          {.sourceDocumentId = document, .sourceBegin = 9, .sourceEnd = 12},
          {.sourceDocumentId = document, .sourceBegin = 9, .sourceEnd = 15}};
    }
  };
  world.services.language.references =
      std::make_unique<SharedStartReferences>(declaration, documents[0]->id);
  const auto found = world.at(*documents[0], 0, 10, false);
  CHECK(found.size() == 2);
  if (found.size() != 2) return;
  CHECK(names(found[0], "file:///w/a.ws", 0, 9, 12));
  CHECK(names(found[1], "file:///w/a.ws", 0, 9, 15));
}

}  // namespace

int main() {
  cursiv::test::countExpectations();
  the_answer_crosses_documents_in_reading_order();
  the_declaration_joins_only_when_asked();
  reference_columns_follow_utf16_across_lines();
  distinct_ranges_at_one_start_are_preserved();
  return cursiv::test::report("DefaultReferencesProvider_test");
}
