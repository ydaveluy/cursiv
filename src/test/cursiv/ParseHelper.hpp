// Builds a document from one text, and removes it again. The
// document is added to the workspace store, so what a helper returns is
// reachable by URI until `clearDocuments` removes it.
#pragma once

#include <memory>
#include <optional>
#include <source_location>
#include <span>
#include <string>
#include <string_view>

#include "cursiv/Disposable.hpp"
#include "cursiv/ParseHelperOptions.hpp"
#include "cursiv/syntax-tree/ParseResult.hpp"
#include "cursiv/utils/Cancellation.hpp"

namespace cursiv {
class Parser;
struct CoreServices;
struct Document;
struct SharedCoreServices;
}  // namespace cursiv

namespace cursiv::test {

[[nodiscard]] std::shared_ptr<Document> parseHelper(
    const CoreServices& services, std::string text,
    const ParseHelperOptions& options = {});

// The same, refusing a document the parse left no tree on.
[[nodiscard]] std::shared_ptr<Document> parseDocument(
    const CoreServices& services, std::string text,
    const ParseHelperOptions& options = {});

// Checks that a text parses without a diagnostic and gives an AST.
// The returned result borrows the text.
ParseResult expectCleanParse(
    const Parser& parser, std::string_view text, std::string_view message = {},
    const std::source_location& at = std::source_location::current());

// Checks the tree and diagnostics against any text, valid or not. The
// returned result borrows the text.
ParseResult expectValidTree(
    const Parser& parser, std::string_view text, std::string_view message = {},
    const std::source_location& at = std::source_location::current());

// Removes the documents given from the workspace, or every one when no list is
// given.
void clearDocuments(
    const SharedCoreServices& shared,
    std::optional<std::span<const std::shared_ptr<Document>>> documents = {});
void clearDocuments(
    const CoreServices& services,
    std::optional<std::span<const std::shared_ptr<Document>>> documents = {});

namespace detail {
// What keeps the tree and diagnostics of a parse from being valid over its
// text, or nothing.
[[nodiscard]] std::string tree_fault(const ParseResult& result,
                                     std::string_view text);

// Removes `document` from the workspace when the check that built it ends.
[[nodiscard]] Disposable documentDisposable(const CoreServices& services,
                                            std::shared_ptr<Document> document);

void build_documents(const SharedCoreServices& shared,
                     std::span<const std::shared_ptr<Document>> documents,
                     const BuildOptions& options,
                     const CancellationToken& cancel);
}  // namespace detail
}  // namespace cursiv::test
