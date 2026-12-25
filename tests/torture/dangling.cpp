// The dangling-else grammar through its generated module's type-erased
// parser: corrupted documents parse without a crash or an unreported error,
// and completion.

#include <algorithm>
#include <cstdio>
#include <memory>
#include <string_view>

#include "cursiv/Check.hpp"
#include "cursiv/ExpectedCompletion.hpp"
#include "cursiv/ParseHelper.hpp"
#include "cursiv/parser/Parser.hpp"
#include "cursiv/protocol/Types.hpp"
#include "cursiv/services/LspServices.hpp"
#include "cursiv/syntax-tree/ParseResult.hpp"
#include "election/generated/Election/Module.hpp"
#include "support/Editor.hpp"
#include "support/World.hpp"

namespace lsp = cursiv::lsp;

namespace {

namespace ct = cursiv::test;

struct World : support::World<cursiv::SharedLspServices> {
  cursiv::LspServices* lang = &support::add_language<cursiv::LspServices>(
      shared, {"dangling", {".dangling"}, {}},
      telect::generated::Election::createParser(),
      telect::generated::Election::createAstReflection());

  World() { support::take_both_ranges(shared); }
};

using ct::offers;
using support::offered;

// No label is empty or names a terminal or a rule (`ID`, `Stmt`).
bool labels_are_sane(const lsp::CompletionList& list) {
  for (const lsp::CompletionItem& i : list.items) {
    if (i.label.empty()) return false;
    if (i.label == "ID" || i.label == "Stmt") return false;
  }
  return true;
}

struct Case {
  const char* label;
  std::string_view text;
};

const Case kCases[] = {
    {"missing then", "if a x"},
    {"missing else body", "if a then x else"},
    {"extra else (nothing left to bind)", "if a then x else e else e2"},
    {"truncated keyword", "if a th"},
    {"empty document", ""},
    {"if with no condition", "if then x"},
    {"deep nesting, one corrupted level", "if a then if then x else e"},
};

// A broken document leaves a valid tree and says what is wrong.
void recovery() {
  const std::unique_ptr<cursiv::Parser> engine =
      telect::generated::Election::createParser();
  for (const Case& c : kCases) {
    const cursiv::ParseResult r =
        cursiv::test::expectValidTree(*engine, c.text, c.label);
    CHECK(!r.diagnostics.empty());
  }
}

void completion() {
  const World world;

  // At the start of a document (the trailing ` x` keeps it parseable), the
  // entry's opener `if` is offered.
  lsp::CompletionList list = offered(*world.lang, "<|> x");
  CHECK(labels_are_sane(list));
  CHECK(offers(list, "if"));

  // After `if `, a condition is expected: neither `then` nor `else` is
  // offered.
  list = offered(*world.lang, "if <|>a then x");
  CHECK(labels_are_sane(list));
  CHECK(!offers(list, "then"));
  CHECK(!offers(list, "else"));

  // Inside `then`: the replace range covers the whole word, so accepting it
  // does not leave `thenen`.
  list = offered(*world.lang, "if a th<|>en x");
  CHECK(labels_are_sane(list));
  const auto item =
      std::ranges::find(list.items, "then", &lsp::CompletionItem::label);
  if (item != list.items.end() && item->textEdit.has_value()) {
    const auto& edit = std::get<lsp::InsertReplaceEdit>(*item->textEdit);
    CHECK(edit.replace.start.character == 5);
    CHECK(edit.replace.end.character == 9);
  }

  // Right after `then`, with no space before the caret.
  list = offered(*world.lang, "if a then<|> x");
  CHECK(labels_are_sane(list));

  // Past a parse error: an identifier sits where `then` is expected.
  list = offered(*world.lang, "if a x th<|>");
  CHECK(labels_are_sane(list));
}

}  // namespace

void torture_dangling() {
  recovery();
  completion();
}
