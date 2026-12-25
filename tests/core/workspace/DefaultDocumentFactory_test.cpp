// Where a URI becomes a parsed document: the URI normalized, the language
// routed through the registry, the bytes read once, the tree cut from them.

#include "cursiv/workspace/DefaultDocumentFactory.hpp"

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "cursiv/Check.hpp"
#include "cursiv/services/CoreServices.hpp"
#include "cursiv/services/ServiceRegistry.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/utils/UriUtils.hpp"
#include "cursiv/workspace/DefaultDocumentBuilder.hpp"
#include "cursiv/workspace/DefaultDocuments.hpp"
#include "cursiv/workspace/Documents.hpp"
#include "cursiv/workspace/FileSystemProvider.hpp"
#include "cursiv/workspace/LocalFileSystemProvider.hpp"
#include "cursiv/workspace/TextDocument.hpp"
#include "support/ScratchFolder.hpp"
#include "support/Throws.hpp"
#include "support/WorkspaceWorld.hpp"
#include "support/World.hpp"
namespace {

using support::install;
using support::scratch_folder;
using support::stopped_token;

const std::string kSource = "datatype String\nentity A { x : String }\n";

// A workspace with one language and no disk under it.
struct World : support::CoreWorkspace {
  cursiv::DefaultDocumentFactory factory{shared};
};

void a_text_becomes_a_parsed_document() {
  World world;
  const auto d =
      world.factory.fromString(kSource, "file:///w/a.ws", cursiv::kNoCancel);

  CHECK(d != nullptr);
  CHECK(d->uri == "file:///w/a.ws");
  CHECK(d->state.load() == cursiv::DocumentState::Parsed);
  CHECK(d->parseResult.accepted);
  CHECK(d->hasAst());
  CHECK(!d->parseRecovered());
  // The language routed by extension is set on the text document.
  CHECK(d->textDocument().languageId() == "workspace");
  CHECK(d->textDocument().version() == 0);
  // Not stored: the factory creates, `Documents` stores.
  CHECK(!world.shared.documents->hasDocument("file:///w/a.ws"));

  // The root's parent is the document: walking up a tree ends on it, and that
  // is how any node finds the grammar that gives its element ids meaning.
  CHECK(d->parseResult.value->parent == d.get());
  CHECK(d->parseResult.value->getDocument() == d.get());
  // From a node deeper in, too.
  const cursiv::AstNode* deep = d->parseResult.nodes().back();
  CHECK(deep->getDocument() == d.get());
  // A node built by hand belongs to no document.
  const cursiv::AstNode loose;
  CHECK(loose.getDocument() == nullptr);
}

// A spelling the caller wrote is not the name the document is known by.
void the_uri_is_normalized_once() {
  World world;
  const auto d =
      world.factory.fromString(kSource, "FILE:/w/a%2Ews", cursiv::kNoCancel);
  CHECK(d->uri == "file:///w/a.ws");
  CHECK(d->textDocument().uri() == "file:///w/a.ws");
}

void a_language_nobody_registered_has_no_document() {
  World world;
  CHECK(support::throws<cursiv::ServiceRegistryError>([&] {
    (void)world.factory.fromString("x", "file:///w/a.txt", cursiv::kNoCancel);
  }));
}

void a_broken_text_is_still_a_document() {
  World world;
  const auto d =
      world.factory.fromString("datatype String\nentity A { x  String }\n",
                               "file:///w/a.ws", cursiv::kNoCancel);
  CHECK(d->hasAst());
  CHECK(d->parseRecovered());
  CHECK(!d->parseResult.diagnostics.empty());
}

void a_uri_is_read_from_the_disk_it_names() {
  const auto dir = scratch_folder("cursiv_factory_lane");
  std::ofstream(dir / "a.ws", std::ios::binary) << kSource;
  const std::string uri = cursiv::pathToFileUri((dir / "a.ws").string());

  World world;
  install<cursiv::LocalFileSystemProvider>(world.shared.fileSystemProvider);
  const auto d = world.factory.fromUri(uri, cursiv::kNoCancel);
  CHECK(d->uri == uri);
  CHECK(d->textDocument().getText() == kSource);
  CHECK(d->parseResult.accepted);

  // Nothing readable behind it is not a document.
  CHECK(support::throws<cursiv::FileSystemError>([&] {
    (void)world.factory.fromUri(
        cursiv::pathToFileUri((dir / "gone.ws").string()), cursiv::kNoCancel);
  }));
  std::filesystem::remove_all(dir);
}

// A workspace with no disk cannot answer `fromUri`, and says so.
void without_a_disk_a_uri_is_not_readable() {
  World world;
  CHECK(support::throws<cursiv::FileSystemError>([&] {
    (void)world.factory.fromUri("file:///w/a.ws", cursiv::kNoCancel);
  }));
}

// A closed document's truth is the disk: an update reads it again, and a
// document nothing readable stands behind keeps the text it holds.
void an_update_reads_the_disk_again() {
  const auto dir = scratch_folder("cursiv_factory_update");
  const auto write = [&](const std::string& text) {
    std::ofstream(dir / "a.ws", std::ios::binary) << text;
  };
  write(kSource);
  const std::string uri = cursiv::pathToFileUri((dir / "a.ws").string());
  World world;
  install<cursiv::LocalFileSystemProvider>(world.shared.fileSystemProvider);
  const auto d = world.factory.fromUri(uri, cursiv::kNoCancel);
  const std::string edited = "datatype Other\n";
  write(edited);
  const auto revision = d->buildRevision;
  world.factory.update(*d, cursiv::kNoCancel);
  CHECK(d->buildRevision == revision + 1);
  CHECK(d->textDocument().getText() == edited);
  CHECK(d->parseResult.accepted);

  // An open document outranks the disk.
  d->isOpen = true;
  write(kSource);
  world.factory.update(*d, cursiv::kNoCancel);
  CHECK(d->textDocument().getText() == edited);

  // Gone from the disk, the text held is what there is.
  d->isOpen = false;
  std::filesystem::remove_all(dir);
  world.factory.update(*d, cursiv::kNoCancel);
  CHECK(d->textDocument().getText() == edited);
}

// The rebuild tears the previous build down: nothing of it survives into the
// next, and the revision moves so a stale key can be told apart.
void an_update_reparses_from_scratch() {
  World world;
  const auto d =
      world.factory.fromString(kSource, "file:///w/a.ws", cursiv::kNoCancel);
  d->diagnostics.push_back({});
  d->state = cursiv::DocumentState::Validated;
  const std::uint64_t before = d->buildRevision;

  world.factory.update(*d, cursiv::kNoCancel);
  CHECK(d->state.load() == cursiv::DocumentState::Parsed);
  // The rebuild re-parents the new root: the old one is gone with its tree.
  CHECK(d->parseResult.value->getDocument() == d.get());
  CHECK(d->diagnostics.empty());
  CHECK(d->buildRevision == before + 1);
  CHECK(d->parseResult.accepted);
  CHECK(d->hasAst());
}

void a_cancelled_token_makes_no_document() {
  World world;
  // Typed: the abort is a cancellation, not some other failure in disguise.
  CHECK(support::throws<cursiv::OperationCancelled>([&] {
    (void)world.factory.fromString(kSource, "file:///w/a.ws", stopped_token());
  }));
}

// A text the client already versioned comes in whole, version kept.
void a_text_document_becomes_a_parsed_document() {
  World world;
  const auto d = world.factory.fromTextDocument(
      cursiv::TextDocument::create("file:///w/a.ws", "workspace", 7,
                                   std::string(kSource)),
      cursiv::kNoCancel);
  CHECK(d != nullptr);
  CHECK(d->textDocument().version() == 7);
  CHECK(d->parseResult.accepted && d->hasAst());

  // `create` parses nothing: the document waits at `Changed`, its language
  // resolved and named, for `update` to parse it.
  const auto waiting = world.factory.create(cursiv::TextDocument::create(
      "FILE:/w/b%2Ews", {}, 3, std::string(kSource)));
  CHECK(waiting->uri == "file:///w/b.ws");
  CHECK(waiting->state.load() == cursiv::DocumentState::Changed);
  CHECK(waiting->language != nullptr);
  CHECK(waiting->textDocument().languageId() == "workspace");
  CHECK(waiting->textDocument().version() == 3);
  CHECK(!waiting->hasAst());
  world.factory.update(*waiting, cursiv::kNoCancel);
  CHECK(waiting->state.load() == cursiv::DocumentState::Parsed);
  CHECK(waiting->parseResult.accepted && waiting->hasAst());
}

void from_text_document_preserves_the_buffer_and_client_metadata() {
  World world;
  std::string source = kSource;
  source.resize(64 * 1024, ' ');
  for (const std::string_view id : {"", "editor-ws"}) {
    auto input = cursiv::TextDocument::create("FILE:/w/a%2Ews", std::string(id),
                                              7, source);
    const auto buffer =
        reinterpret_cast<std::uintptr_t>(input.getText().data());
    const auto d =
        world.factory.fromTextDocument(std::move(input), cursiv::kNoCancel);
    const auto& text = d->textDocument();
    CHECK(reinterpret_cast<std::uintptr_t>(text.getText().data()) == buffer);
    CHECK(text.getText() == source);
    CHECK(text.languageId() == (id.empty() ? "workspace" : id));
    CHECK(text.version() == 7 && text.uri() == "FILE:/w/a%2Ews");
    CHECK(d->uri == "file:///w/a.ws" && d->language == world.ws);
  }
}

// The LSP layer, which holds the client's newest text, installs it here: same
// object, same id, back to `Changed` with nothing parsed yet.
void an_attached_text_takes_the_document_back_down() {
  World world;
  const auto d =
      world.factory.fromString(kSource, "file:///w/a.ws", cursiv::kNoCancel);
  d->state = cursiv::DocumentState::Validated;
  const cursiv::DocumentId id = d->id;

  world.factory.attachTextDocument(
      *d, cursiv::TextDocument::create("file:///w/a.ws", "workspace", 2,
                                       "datatype Fresh\n"));
  CHECK(d->id == id);
  CHECK(d->state.load() == cursiv::DocumentState::Changed);
  CHECK(d->textDocument().getText() == "datatype Fresh\n");
  CHECK(d->textDocument().version() == 2);

  // A text no language claims is refused, and the document stays whole.
  world.factory.update(*d, cursiv::kNoCancel);
  const auto other = world.factory.fromTextDocument(
      cursiv::TextDocument::create("untitled:script", "workspace", 1,
                                   std::string(kSource)),
      cursiv::kNoCancel);
  CHECK(support::throws<cursiv::ServiceRegistryError>([&] {
    world.factory.attachTextDocument(
        *other, cursiv::TextDocument::create(other->uri, "unknown", 2, "x"));
  }));
  CHECK(other->textDocument().getText() == kSource);
  CHECK(other->textDocument().version() == 1);
  CHECK(other->language == world.ws && other->hasAst());
}

// An edit moves the document's own text, same object, back to `Changed`; one
// that rewrites its range with the same bytes, or none, moves only the version.
void an_edit_moves_the_text_in_place() {
  using Change = cursiv::TextDocumentContentChangeEvent;
  World world;
  const auto d =
      world.factory.fromString(kSource, "file:///w/a.ws", cursiv::kNoCancel);
  d->state = cursiv::DocumentState::Validated;
  const cursiv::DocumentId id = d->id;
  const std::string before(d->textDocument().getText());

  const Change same[] = {{cursiv::Range{{0, 0}, {0, 8}}, before.substr(0, 8)}};
  CHECK(!world.factory.updateTextDocument(*d, same, 2));
  CHECK(d->state.load() == cursiv::DocumentState::Validated);
  CHECK(d->textDocument().getText() == before);
  CHECK(d->textDocument().version() == 2);
  CHECK(!world.factory.updateTextDocument(*d, {}, 3));
  CHECK(d->state.load() == cursiv::DocumentState::Validated);
  CHECK(d->textDocument().version() == 3);

  const Change edit[] = {{cursiv::Range{{0, 0}, {0, 0}}, "datatype Fresh\n"}};
  CHECK(world.factory.updateTextDocument(*d, edit, 4));
  CHECK(d->id == id);
  CHECK(d->state.load() == cursiv::DocumentState::Changed);
  CHECK(d->textDocument().getText() == "datatype Fresh\n" + before);
  CHECK(d->textDocument().version() == 4);
  CHECK(d->textDocument().offsetAt({1, 0}, cursiv::kNoCancel) == 15);
}

}  // namespace

int main() {
  a_text_becomes_a_parsed_document();
  the_uri_is_normalized_once();
  a_language_nobody_registered_has_no_document();
  a_broken_text_is_still_a_document();
  a_uri_is_read_from_the_disk_it_names();
  without_a_disk_a_uri_is_not_readable();
  an_update_reparses_from_scratch();
  an_update_reads_the_disk_again();
  a_cancelled_token_makes_no_document();
  a_text_document_becomes_a_parsed_document();
  from_text_document_preserves_the_buffer_and_client_metadata();
  an_attached_text_takes_the_document_back_down();
  an_edit_moves_the_text_in_place();
  return cursiv::test::report("DefaultDocumentFactory_test");
}
