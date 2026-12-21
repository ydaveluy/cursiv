#include "cursiv/workspace/DefaultDocumentFactory.hpp"

#include <memory>
#include <string>
#include <string_view>
#include <utility>

#include "cursiv/observability/ObservabilitySink.hpp"
#include "cursiv/parser/Parser.hpp"
#include "cursiv/services/CoreServices.hpp"
#include "cursiv/services/ServiceRegistry.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/utils/UriUtils.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/DocumentBuilder.hpp"
#include "cursiv/workspace/FileSystemProvider.hpp"
#include "cursiv/workspace/LanguageServiceError.hpp"
#include "cursiv/workspace/TextDocument.hpp"

namespace cursiv {

const CoreServices& DefaultDocumentFactory::servicesFor(
    std::string_view uri, std::string_view languageId) const {
  return shared.serviceRegistry->getServices(uri, languageId);
}

void DefaultDocumentFactory::dropTree(Document& document) const {
  // What the build derived goes first: the index rows and the references of
  // other documents point into this tree. A document at `Changed` has none,
  // which is every call the builder makes.
  if (document.state.load() != DocumentState::Changed)
    shared.documentBuilder->resetToState(document, DocumentState::Changed);
  resetForRebuild(document);
}

void DefaultDocumentFactory::parse(Document& document,
                                   const CoreServices& services,
                                   const CancellationToken& cancelToken) const {
  throwIfCancelled(cancelToken);
  // The result views the document's own text, which the document owns and
  // outlives it.
  document.parseResult = parseDocumentText(
      services, document.uri, document.textDocument().getText(), cancelToken);
  // The root's parent is the document, which is how a node finds it back.
  if (document.parseResult.value != nullptr)
    document.parseResult.value->parent = &document;
}

void DefaultDocumentFactory::parseDocument(
    Document& document, const CancellationToken& token) const {
  try {
    detail::language_call("Parsing",
                          [&] { parse(document, *document.language, token); });
    document.state = DocumentState::Parsed;
  } catch (const detail::LanguageServiceError& error) {
    document.parseResult = ParseResult{};
    document.state = DocumentState::Changed;
    document.reportBuildFailure(error.what());
  }
}

std::shared_ptr<Document> DefaultDocumentFactory::create(
    TextDocument textDocument) const {
  std::string uri = normalizeUri(textDocument.uri());
  const CoreServices& services = servicesFor(uri, textDocument.languageId());
  textDocument.setDefaultLanguageId(services.languageMetaData.languageId);
  const auto document =
      std::make_shared<Document>(std::move(textDocument), std::move(uri));
  document->language = &services;
  return document;
}

std::shared_ptr<Document> DefaultDocumentFactory::fromTextDocument(
    TextDocument textDocument, const CancellationToken& cancelToken) const {
  const std::shared_ptr<Document> document = create(std::move(textDocument));
  parseDocument(*document, cancelToken);
  return document;
}

std::shared_ptr<Document> DefaultDocumentFactory::fromString(
    std::string text, std::string_view uri,
    const CancellationToken& cancelToken) const {
  const std::string canonical = normalizeUri(uri);
  const CoreServices& services = servicesFor(canonical, {});
  // Disk content is version 0: it has no client to set one.
  return fromTextDocument(
      TextDocument::create(canonical, services.languageMetaData.languageId, 0,
                           std::move(text)),
      cancelToken);
}

std::shared_ptr<Document> DefaultDocumentFactory::fromUri(
    std::string_view uri, const CancellationToken& cancelToken) const {
  throwIfCancelled(cancelToken);
  const std::string canonical = normalizeUri(uri);
  return fromString(shared.fileSystemProvider->readFile(canonical), canonical,
                    cancelToken);
}

Document& DefaultDocumentFactory::update(
    Document& document, const CancellationToken& cancelToken) const {
  throwIfCancelled(cancelToken);
  dropTree(document);
  // The truth is the client's buffer while a tab is open, the disk otherwise;
  // a text nothing readable stands behind is kept as it is.
  if (!document.isOpen) {
    try {
      std::string text = shared.fileSystemProvider->readFile(document.uri);
      if (text != document.textDocument().getText()) {
        textDocumentOf(document) = TextDocument::create(
            document.uri, std::string(document.textDocument().languageId()), 0,
            std::move(text));
      }
    } catch (const FileSystemError&) {
      // Nothing readable: keep the current text. A document with none is a file
      // found and then lost, and the reader should know.
      if (document.textDocument().getText().empty())
        shared.observabilitySink->publish(
            {.severity = ObservationSeverity::Warning,
             .code = ObservationCode::WorkspaceDocumentReadFailed,
             .message = "failure to read a new document",
             .uri = document.uri,
             .languageId = {}});
    }
  }
  const CoreServices& services =
      servicesFor(document.uri, document.textDocument().languageId());
  document.language = &services;
  parseDocument(document, cancelToken);
  return document;
}

Document& DefaultDocumentFactory::attachVersion(Document& document,
                                                std::int64_t version) const {
  // The one change with no tree to drop: nothing derived from the text moves.
  TextDocument::update(textDocumentOf(document), {}, version);
  return document;
}

Document& DefaultDocumentFactory::attachTextDocument(
    Document& document, TextDocument textDocument) const {
  // The tree goes before the bytes it slices: every view the previous parse
  // handed out points into the text about to be replaced.
  dropTree(document);
  textDocumentOf(document) = std::move(textDocument);
  // The new text carries the client's languageId, which is half of what the
  // language is resolved from.
  document.language =
      &servicesFor(document.uri, document.textDocument().languageId());
  return document;
}

bool DefaultDocumentFactory::updateTextDocument(
    Document& document, std::span<const TextDocumentContentChangeEvent> changes,
    std::int64_t version) const {
  if (changes.empty()) return false;
  const TextDocument& text = document.textDocument();
  // Only a lone change is compared, over its own range.
  if (const TextDocumentContentChangeEvent& c = changes.front();
      changes.size() == 1 &&
      (c.range ? text.getText(*c.range, kNoCancel) : text.getText()) == c.text)
    return false;
  // The tree goes before the bytes it slices move.
  dropTree(document);
  TextDocument::update(textDocumentOf(document), changes, version);
  return true;
}

}  // namespace cursiv
