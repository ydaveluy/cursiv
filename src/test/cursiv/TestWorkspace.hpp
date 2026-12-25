#pragma once

#include <initializer_list>
#include <map>
#include <memory>
#include <optional>
#include <source_location>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "cursiv/Disposable.hpp"
#include "cursiv/ReplacedIndices.hpp"
#include "cursiv/protocol/Types.hpp"
#include "cursiv/services/CoreServices.hpp"
#include "cursiv/text/Range.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/workspace/BuildOptions.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/TextDocument.hpp"

namespace cursiv::test {

namespace detail {
enum class NavigationQuery;
}

struct TestFile {
  std::string_view uri, text, languageId{};
};

struct MarkedDocument {
  std::shared_ptr<Document> document;
  std::vector<NamedMarker> markers;
  // Exactly one marker must have the label. A caret gives an empty range.
  [[nodiscard]] TextRange range(std::string_view label) const;
  [[nodiscard]] Range lspRange(std::string_view label) const;

  [[nodiscard]] std::optional<lsp::SignatureHelp> signatureHelp(
      std::string_view label, const CancellationToken& cancel,
      std::optional<lsp::SignatureHelpContext> context = {}) const;
  [[nodiscard]] std::vector<lsp::InlayHint> inlayHints(
      std::string_view label, const CancellationToken& cancel) const;
};

// The files leave the workspace with their `TestWorkspace`.
class TestWorkspace {
 public:
  explicit TestWorkspace(const SharedCoreServices& shared) : _shared(shared) {}
  TestWorkspace(const TestWorkspace&) = delete;
  TestWorkspace& operator=(const TestWorkspace&) = delete;

  // All files join the same build. A file already here takes its new text and
  // markers. The result follows the input order.
  std::vector<std::shared_ptr<Document>> parse(
      std::span<const TestFile> files, const CancellationToken& cancel,
      const BuildOptions& options = {}, const MarkerSyntax& syntax = {},
      const std::source_location& at = std::source_location::current());
  std::vector<std::shared_ptr<Document>> parse(
      std::initializer_list<TestFile> files, const CancellationToken& cancel,
      const BuildOptions& options = {}, const MarkerSyntax& syntax = {},
      const std::source_location& at = std::source_location::current()) {
    return parse(std::span(files), cancel, options, syntax, at);
  }

  [[nodiscard]] const MarkedDocument& at(std::string_view uri) const;
  void clear();
  void expectDefinition(
      std::string_view uri, std::string_view label,
      const CancellationToken& cancel, bool fullRange = false,
      const std::source_location& at = std::source_location::current()) const;
  void expectDeclaration(
      std::string_view uri, std::string_view label,
      const CancellationToken& cancel, bool fullRange = false,
      const std::source_location& at = std::source_location::current()) const;
  void expectImplementation(
      std::string_view uri, std::string_view label,
      const CancellationToken& cancel, bool fullRange = false,
      const std::source_location& at = std::source_location::current()) const;
  void expectTypeDefinition(
      std::string_view uri, std::string_view label,
      const CancellationToken& cancel, bool fullRange = false,
      const std::source_location& at = std::source_location::current()) const;
  void expectReferences(
      std::string_view uri, std::string_view label,
      const CancellationToken& cancel, bool includeDeclaration = false,
      const std::source_location& at = std::source_location::current()) const;
  void rename(std::string_view uri, std::string_view label,
              std::string_view newName, const CancellationToken& cancel,
              const std::source_location& at = std::source_location::current());

 private:
  struct Change {
    TextDocument text;
    std::vector<NamedMarker> markers;
  };
  void replaceTexts(std::map<std::string, Change, std::less<>> changes,
                    const CancellationToken& cancel);
  void expectTargets(std::string_view uri, std::string_view label,
                     detail::NavigationQuery query, bool fullRange,
                     const CancellationToken& cancel,
                     const std::source_location& at) const;
  void applyRename(std::string_view uri, std::string_view label,
                   std::string_view newName, const CancellationToken& cancel);
  const SharedCoreServices& _shared;
  std::map<std::string, MarkedDocument, std::less<>> _documents;
  Disposable _cleanup{[this] { clear(); }};
};

}  // namespace cursiv::test
