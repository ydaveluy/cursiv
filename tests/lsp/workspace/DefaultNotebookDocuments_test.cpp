// The notebooks as the client describes them, whichever way it writes a URI.
#include "cursiv/workspace/DefaultNotebookDocuments.hpp"

#include <optional>
#include <string>
#include <vector>

#include "cursiv/Check.hpp"
#include "cursiv/protocol/Types.hpp"

namespace lsp = cursiv::lsp;

namespace {

void a_uri_written_another_way_names_the_same_notebook() {
  cursiv::DefaultNotebookDocuments notebooks{
      lsp::NotebookDocumentSyncOptions{}};
  lsp::DidOpenNotebookDocumentParams open;
  open.notebookDocument.uri = "file:///w/a%20book.nb";
  open.notebookDocument.version = 1;
  open.notebookDocument.cells = {{.kind = lsp::NotebookCellKind::Code,
                                  .document = "cell:/w/a%20book#one"}};
  notebooks.didOpen(open);
  CHECK(notebooks.getNotebookDocument("file:///w/a book.nb").has_value());
  CHECK(notebooks.getNotebookCell("cell:/w/a book#one").has_value());

  lsp::DidChangeNotebookDocumentParams change;
  change.notebookDocument = {.version = 2, .uri = "file:///w/a book.nb"};
  change.change.cells.emplace().data = {{.kind = lsp::NotebookCellKind::Markup,
                                         .document = "cell:/w/a book#one"}};
  notebooks.didChange(change);
  const std::optional<lsp::NotebookDocument> changed =
      notebooks.findNotebookDocumentForCell("cell:/w/a%20book#one");
  CHECK(changed.has_value() && changed->version == 2);
  CHECK(changed->cells.size() == 1 &&
        changed->cells.front().kind == lsp::NotebookCellKind::Markup);

  // A change of a notebook closed before it is ignored.
  notebooks.didClose({.notebookDocument = {.uri = "file:///w/a book.nb"}});
  notebooks.didChange(change);
  CHECK(!notebooks.getNotebookDocument("file:///w/a%20book.nb").has_value());
  CHECK(!notebooks.getNotebookCell("cell:/w/a%20book#one").has_value());
}

}  // namespace

int main() {
  a_uri_written_another_way_names_the_same_notebook();
  return 0;
}
