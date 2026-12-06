// Builds a document from one text, and removes it again. The
// document is added to the workspace store, so what a helper returns is
// reachable by URI until `clearDocuments` removes it.
#pragma once

#include <memory>
#include <span>
#include <string>
#include <string_view>

#include "cursiv/ParseHelperOptions.hpp"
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

// Parses any text, valid or not, and expects a syntax tree, with that tree and
// every diagnostic within the text.
void expectValidTree(const Parser& parser, std::string_view text,
                     std::string_view message = {});

// The named documents, or -- empty -- every one the workspace holds.
void clearDocuments(const SharedCoreServices& shared,
                    std::span<const std::shared_ptr<Document>> documents = {});
void clearDocuments(const CoreServices& services,
                    std::span<const std::shared_ptr<Document>> documents = {});

namespace detail {
void build_documents(const SharedCoreServices& shared,
                     std::span<const std::shared_ptr<Document>> documents,
                     const BuildOptions& options,
                     const CancellationToken& cancel);
}
}  // namespace cursiv::test
