#include "cursiv/navigation/DefaultRenameProvider.hpp"

#include <initializer_list>
#include <memory>
#include <optional>
#include <source_location>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "cursiv/Check.hpp"
#include "cursiv/ExpectFunction.hpp"
#include "cursiv/ExpectedHover.hpp"
#include "cursiv/ExpectedRename.hpp"
#include "cursiv/ExpectedSymbols.hpp"
#include "cursiv/ExpectedWorkspaceSymbols.hpp"
#include "cursiv/TestWorkspace.hpp"
#include "cursiv/content/DefaultTextDocumentContentProvider.hpp"
#include "cursiv/navigation/RenameProvider.hpp"
#include "cursiv/parser/Parser.hpp"
#include "cursiv/protocol/Types.hpp"
#include "cursiv/references/References.hpp"
#include "cursiv/rpc/RequestError.hpp"
#include "cursiv/syntax-tree/AstNode.hpp"
#include "cursiv/text/Position.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/TextDocument.hpp"
#include "support/ModuleWorld.hpp"
#include "support/Throws.hpp"
#include "support/UnplacedNames.hpp"
#include "support/WorkspaceWorld.hpp"

namespace {

namespace ct = cursiv::test;

using support::ModuleWorld;
using support::UnplacedNames;

// The workspace language: references cross documents, and identifiers exclude
// the keywords.
using World = support::LspWorkspace;

// One file: its text, and what it reads once the name is changed.
struct Renamed {
  std::string_view uri, before, after;
};

// Renames what stands at the `<|at>` of the first file, then reads every file.
void expect_renamed(
    const cursiv::SharedCoreServices& shared, std::string_view newName,
    std::initializer_list<Renamed> files,
    const std::source_location& at = std::source_location::current()) {
  std::vector<ct::TestFile> before;
  for (const Renamed& file : files) before.push_back({file.uri, file.before});
  ct::TestWorkspace fixture(shared);
  fixture.parse(before, cursiv::kNoCancel);
  fixture.rename(files.begin()->uri, "at", newName, cursiv::kNoCancel, at);
  for (const Renamed& file : files)
    ct::expectedFunction(
        fixture.at(file.uri).document->textDocument().getText(), file.after,
        file.uri, at);
}

// A keyword names nothing: `nullopt` tells the client not to open a rename
// box.
void a_keyword_is_not_renamable() {
  const World world;
  ct::expectRename(*world.ws, {.text = "dat<|>atype String\n",
                               .newName = "Text",
                               .nothingUnderCaret = true});
  // The name beside it is renamable.
  ct::expectRename(*world.ws,
                   {.text = "datatype <|S<|>tring|>\n", .newName = "Text"});
}

// A declaration whose name is not written has none to rename: no edit box
// opens on its references either.
void a_name_that_is_not_written_is_not_renamable() {
  const World world;
  world.ws->nameProvider = std::make_unique<UnplacedNames>(*world.ws);
  ct::expectRename(*world.ws, {.text = "datatype String\n"
                                       "entity E { f : <|>String }\n",
                               .newName = "Text",
                               .nothingUnderCaret = true});
}

// Asked from a reference, in a document that does not declare the name. The
// edits are filed under each document's own URI, `~` included.
void a_rename_crosses_the_documents_that_name_it() {
  const World world;
  expect_renamed(
      world.shared, "Text",
      {{"file:///w/b.ws", "entity E { f : <|at>String }\n",
        "entity E { f : Text }\n"},
       {"file:///w/a~b.ws", "datatype String\n", "datatype Text\n"}});
}

// The content provider's documents have no file to edit: a rename that reaches
// one is refused.
void a_served_document_is_never_renamed() {
  World world;
  const auto documents =
      world.built({{"builtin:/lib.ws", "datatype String\n"},
                   {"file:///w/a.ws", "datatype T\nentity E { f : String }\n"},
                   {"builtin:/use.ws", "entity F { f : T g : Missing }\n"}});
  const auto opens = [&](const cursiv::Document& document,
                         cursiv::Position caret) {
    return world.ws->renameProvider
        ->prepareRename(document, caret, cursiv::kNoCancel)
        .has_value();
  };
  const auto refuses = [&](const cursiv::Document& document,
                           cursiv::Position caret) {
    return support::throws<cursiv::RequestError>([&] {
      (void)world.ws->renameProvider->rename(document, caret, "Text",
                                             cursiv::kNoCancel);
    });
  };
  const cursiv::Document& library = *documents[0];
  const cursiv::Document& file = *documents[1];
  const cursiv::Document& use = *documents[2];
  constexpr cursiv::Position kUseOfString{1, 15};
  constexpr cursiv::Position kMissing{0, 21};
  CHECK(opens(library, {0, 9}) && opens(file, kUseOfString) &&
        opens(use, kMissing));
  CHECK(!refuses(file, kUseOfString));

  world.shared.textDocumentContentProvider =
      std::make_unique<cursiv::DefaultTextDocumentContentProvider>(
          world.shared, std::vector<std::string>{"builtin"});
  CHECK(!opens(library, {0, 9}) && !opens(file, kUseOfString) &&
        !opens(use, kMissing));
  CHECK(refuses(library, {0, 9}) && refuses(file, kUseOfString) &&
        refuses(use, kMissing));
  // The served document only names this one: the rename finds it out.
  CHECK(refuses(file, {0, 9}));
}

// An unresolved name is often a typo: only that site is rewritten.
void an_unresolved_reference_renames_its_own_site() {
  const World world;
  ct::expectRename(*world.ws, {.text = "entity E { f : <|M<|>issing|> }\n",
                               .newName = "String"});
}

// The new name is checked by the language that declares the symbol: the
// document is read back with it, and a name that lexes as two words, or an
// empty name, is refused.
void a_new_name_the_language_would_not_read_back_is_refused() {
  const World world;
  for (const std::string_view refused : {"Two Words", ""})
    ct::expectRename(*world.ws, {.text = "datatype <|>String\n"
                                         "entity E { f : String }\n",
                                 .newName = std::string(refused),
                                 .nameRefused = true});
}

// In a repaired document, a new name that is not read back as the name is
// refused; a valid one is accepted.
void a_repaired_document_refuses_what_is_not_read_as_the_name() {
  const World world;
  for (const std::string_view refused : {"1", "{", ":", "/* c */"})
    ct::expectRename(*world.ws, {.text = "datatype <|>String :\n"
                                         "entity E { f : String }\n",
                                 .newName = std::string(refused),
                                 .nameRefused = true});
  ct::expectRename(*world.ws, {.text = "datatype <|<|>String|> :\n"
                                       "entity E { f : <|String|> }\n",
                               .newName = "Text"});
  // At a reference: `a.` reads as a qualified name only once the repair
  // inserts its last segment.
  for (const std::string_view refused : {"1", "{", "a."})
    ct::expectRename(*world.ws, {.text = "entity E { f : <|>Missing :\n",
                                 .newName = std::string(refused),
                                 .nameRefused = true});
  ct::expectRename(*world.ws, {.text = "entity E { f : <|<|>Missing|> :\n",
                               .newName = "a.b"});
  // The old name may be one the repair completed; renaming it to a whole name
  // is how the author fixes it.
  ct::expectRename(*world.ws,
                   {.text = "package <|<|>a.|> { }\n", .newName = "a.b"});
}

// Every document the edits touch is read back with its own changes, a
// repaired one too: its reference still reads as the name it renames.
void a_rename_reads_back_every_document_it_edits() {
  const World world;
  expect_renamed(
      world.shared, "Text",
      {{"file:///w/a.ws", "datatype <|at>String\n", "datatype Text\n"},
       {"file:///w/b.ws", "entity E { f : String :\n",
        "entity E { f : Text :\n"}});

  const auto documents =
      world.built({{"file:///w/a.ws", "datatype String\n"},
                   {"file:///w/b.ws", "entity E { f : String :\n"}});
  std::string refusal;
  try {
    (void)world.ws->renameProvider->rename(*documents[0], {0, 9}, "1",
                                           cursiv::kNoCancel);
  } catch (const cursiv::RequestError& refused) {
    CHECK(refused.code() == cursiv::ErrorCodes::RequestFailed);
    refusal = refused.what();
  }
  CHECK(refusal ==
        "cannot rename to '1': the edit would not read back as a name in "
        "file:///w/a.ws");
}

void name_validation_observes_the_requests_cancellation() {
  World world;
  const auto* document = world.built("file:///w/a.ws", "datatype String\n");
  cursiv::CancellationTokenSource cancel;
  struct CancellingParser final : cursiv::Parser {
    std::unique_ptr<const cursiv::Parser> inner;
    cursiv::CancellationTokenSource& cancel;
    mutable bool called = false;
    CancellingParser(std::unique_ptr<const cursiv::Parser> parser,
                     cursiv::CancellationTokenSource& source)
        : inner(std::move(parser)), cancel(source) {}
    const cursiv::Grammar& getGrammar() const noexcept override {
      return inner->getGrammar();
    }
    cursiv::ParseResult parse(
        std::string_view text,
        const cursiv::CancellationToken& token) const override {
      called = true;
      CHECK(token == cancel.get_token());
      cancel.request_stop();
      return inner->parse(text, token);
    }
  };
  auto parser =
      std::make_unique<CancellingParser>(std::move(world.ws->parser), cancel);
  const auto* observer = parser.get();
  world.ws->parser = std::move(parser);
  CHECK(support::throws<cursiv::OperationCancelled>([&] {
    (void)world.ws->renameProvider->rename(*document, {0, 9}, "Text",
                                           cancel.get_token());
  }));
  CHECK(observer->called);
}

void a_local_rename_can_shadow_an_outer_name() {
  const ModuleWorld world;
  expect_renamed(
      world.shared, "B",
      {{"file:///w/a.ws",
        "datatype B\npackage p { datatype <|at>A entity E { f : A } }\n",
        "datatype B\npackage p { datatype B entity E { f : B } }\n"}});
  ct::expectRename(world.services.language,
                   {.text = "package p { datatype <|>A }\n",
                    .newName = "not a name",
                    .nameRefused = true});
}

void a_rename_allows_names_in_separate_scopes() {
  const ModuleWorld world;
  constexpr std::string_view kUse = "entity E { f : p.A g : q.B }\n";
  expect_renamed(world.shared, "B",
                 {{"file:///w/a.ws",
                   "package p { datatype <|at>A }\npackage q { datatype B }\n",
                   "package p { datatype B }\npackage q { datatype B }\n"},
                  {"file:///w/b.ws", kUse, "entity E { f : p.B g : q.B }\n"}});
  // A package may keep its own name.
  expect_renamed(world.shared, "p",
                 {{"file:///w/a.ws",
                   "package <|at>p { datatype A }\npackage q { datatype B }\n",
                   "package p { datatype A }\npackage q { datatype B }\n"},
                  {"file:///w/b.ws", kUse, kUse}});
}

void an_accepted_rename_rewrites_every_site() {
  const World world;
  ct::expectRename(*world.ws, {.text = "datatype <|<|>String|>\n"
                                       "entity E { f : <|String|> }\n",
                               .newName = "Text"});
}

constexpr std::string_view kPackage = "package p { entity E {} }\n";
constexpr std::string_view kQualified = "entity F { f : p.E }\n";

// Renaming a package requalifies what it contains: a site written under the
// old qualifier is rewritten whole, to the new qualified name.
void a_package_rename_requalifies_its_members_sites() {
  const ModuleWorld world;
  expect_renamed(world.shared, "q",
                 {{"file:///w/a.ws", "package <|at>p { entity E {} }\n",
                   "package q { entity E {} }\n"},
                  {"file:///w/b.ws", kQualified, "entity F { f : q.E }\n"}});
}

// A document that only a member's site edits is read back too.
void a_package_rename_reads_back_its_members_sites() {
  const ModuleWorld world;
  const auto documents =
      world.built({{"file:///w/a.ws", std::string(kPackage)},
                   {"file:///w/b.ws", std::string(kQualified)}});
  auto& language = world.services.language;
  auto counting =
      std::make_unique<support::CountingParser>(std::move(language.parser));
  const support::CountingParser& reads = *counting;
  language.parser = std::move(counting);
  CHECK(language.renameProvider
            ->rename(*documents[0], {0, 8}, "q", cursiv::kNoCancel)
            .has_value());
  CHECK(reads.calls == 2);
}

// A member renamed through a qualified site keeps the qualifier: `p.G`, not
// `G`, and `p.E` when the new name is the old one.
void a_qualified_site_keeps_its_qualifier() {
  const ModuleWorld world;
  constexpr std::string_view kSite = "entity F { f : p.<|at>E }\n";
  expect_renamed(world.shared, "G",
                 {{"file:///w/b.ws", kSite, "entity F { f : p.G }\n"},
                  {"file:///w/a.ws", kPackage, "package p { entity G {} }\n"}});
  expect_renamed(world.shared, "E",
                 {{"file:///w/b.ws", kSite, kQualified},
                  {"file:///w/a.ws", kPackage, kPackage}});
}

// Each site is read back with the text written there: of two sites over one
// span the later is written, and a text the grammar does not read as the name
// refuses the whole rename.
void a_site_is_read_back_with_its_own_text() {
  struct Qualifying final : cursiv::DefaultRenameProvider {
    using cursiv::DefaultRenameProvider::DefaultRenameProvider;
    std::string qualifier;

   protected:
    [[nodiscard]] std::vector<RenameSite> renameSites(
        std::span<const cursiv::AstNode* const> targets,
        std::string_view newName,
        const cursiv::CancellationToken& token) const override {
      std::vector<RenameSite> sites =
          DefaultRenameProvider::renameSites(targets, newName, token);
      if (sites.empty()) return sites;
      sites.push_back(sites.back());
      sites.back().text = qualifier + sites.back().text;
      return sites;
    }
  };
  const World world;
  const auto qualify = [&](std::string qualifier) {
    auto provider = std::make_unique<Qualifying>(*world.ws);
    provider->qualifier = std::move(qualifier);
    world.ws->renameProvider = std::move(provider);
  };
  qualify("a..");
  ct::expectRename(*world.ws, {.text = "datatype <|>String\n"
                                       "entity E { f : String }\n",
                               .newName = "Text",
                               .nameRefused = true});
  qualify("a.");
  expect_renamed(
      world.shared, "Text",
      {{"file:///w/a.ws", "datatype <|at>String\nentity E { f : String }\n",
        "datatype Text\nentity E { f : a.Text }\n"}});
}

}  // namespace

int main() {
  cursiv::test::countExpectations();
  a_keyword_is_not_renamable();
  a_rename_crosses_the_documents_that_name_it();
  a_name_that_is_not_written_is_not_renamable();
  a_served_document_is_never_renamed();
  an_unresolved_reference_renames_its_own_site();
  a_new_name_the_language_would_not_read_back_is_refused();
  a_repaired_document_refuses_what_is_not_read_as_the_name();
  a_rename_reads_back_every_document_it_edits();
  name_validation_observes_the_requests_cancellation();
  an_accepted_rename_rewrites_every_site();
  a_local_rename_can_shadow_an_outer_name();
  a_rename_allows_names_in_separate_scopes();
  a_package_rename_requalifies_its_members_sites();
  a_package_rename_reads_back_its_members_sites();
  a_qualified_site_keeps_its_qualifier();
  a_site_is_read_back_with_its_own_text();
  return cursiv::test::report("DefaultRenameProvider_test");
}
