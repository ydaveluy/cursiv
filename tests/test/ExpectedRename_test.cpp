#include "cursiv/ExpectedRename.hpp"

#include <memory>
#include <optional>
#include <string_view>
#include <utility>

#include "cursiv/Check.hpp"
#include "cursiv/navigation/RenameProvider.hpp"
#include "cursiv/protocol/Types.hpp"
#include "cursiv/text/Position.hpp"
#include "cursiv/text/Range.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/workspace/Document.hpp"
#include "support/ModuleWorld.hpp"
#include "support/TestHelpers.hpp"

namespace lsp = cursiv::lsp;

namespace ct = cursiv::test;

namespace {

using support::as_document_changes;
using support::passes;
using World = support::ModuleWorld;

// The rename of a language, its edits changed before a check reads them.
struct ChangedRename final : cursiv::RenameProvider {
  std::unique_ptr<const cursiv::RenameProvider> inner;
  void (*change)(lsp::WorkspaceEdit&);
  ChangedRename(std::unique_ptr<const cursiv::RenameProvider> provider,
                void (*changes)(lsp::WorkspaceEdit&))
      : inner(std::move(provider)), change(changes) {}
  [[nodiscard]] std::optional<cursiv::Range> prepareRename(
      const cursiv::Document& document, cursiv::Position position,
      const cursiv::CancellationToken& cancel) const override {
    return inner->prepareRename(document, position, cancel);
  }
  [[nodiscard]] std::optional<lsp::WorkspaceEdit> rename(
      const cursiv::Document& document, cursiv::Position position,
      std::string_view newName,
      const cursiv::CancellationToken& cancel) const override {
    auto edit = inner->rename(document, position, newName, cancel);
    if (edit.has_value()) change(*edit);
    return edit;
  }
};

// Rename at the caret: the edits cover exactly the marked spans with the new
// name.
void the_name_is_rewritten_where_it_is_used() {
  World world;
  const ct::ExpectedRename input{.text =
                                     "datatype <|S<|>tring|>\n"
                                     "entity Person {\n"
                                     "  name: <|String|>\n"
                                     "}\n",
                                 .newName = "Text"};
  CHECK(passes([&] { ct::expectRename(world.language, input); }));

  // An edit too many, an edit at the wrong place, and another new text.
  ct::ExpectedRename wrong = input;
  wrong.text = "datatype <|S<|>tring|>\nentity Person {\n  name: String\n}\n";
  CHECK(!passes([&] { ct::expectRename(world.language, wrong); }));
  wrong.text =
      "datatype <|S<|>tring|>\nentity <|Person|> {\n  name: String\n}\n";
  CHECK(!passes([&] { ct::expectRename(world.language, wrong); }));
  world.language.renameProvider = std::make_unique<ChangedRename>(
      std::move(world.language.renameProvider), [](lsp::WorkspaceEdit& edit) {
        for (auto& [uri, rows] : edit.changes.value())
          rows.back().newText += "s";
      });
  CHECK(!passes([&] { ct::expectRename(world.language, input); }));
}

// A provider may file its edits as `documentChanges`: the check reads them.
void a_rename_filed_as_document_changes_is_read() {
  World world;
  world.language.renameProvider = std::make_unique<ChangedRename>(
      std::move(world.language.renameProvider), &as_document_changes);
  CHECK(passes([&] {
    ct::expectRename(world.language, {.text = "datatype <|S<|>tring|>\n"
                                              "entity Person {\n"
                                              "  name: <|String|>\n"
                                              "}\n",
                                      .newName = "Text"});
  }));
}

}  // namespace

int main() {
  the_name_is_rewritten_where_it_is_used();
  a_rename_filed_as_document_changes_is_read();
  return cursiv::test::report("ExpectedRename_test");
}
