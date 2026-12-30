#include "cursiv/ParseHelper.hpp"

#include <algorithm>
#include <atomic>
#include <memory>
#include <source_location>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "cursiv/CstInvariants.hpp"
#include "cursiv/Disposable.hpp"
#include "cursiv/ExpectFunction.hpp"
#include "cursiv/ExpectationError.hpp"
#include "cursiv/parser/DefaultParserErrorMessageProvider.hpp"
#include "cursiv/parser/Parser.hpp"
#include "cursiv/services/CoreServices.hpp"
#include "cursiv/services/LanguageMetaData.hpp"
#include "cursiv/services/SharedCoreServices.hpp"
#include "cursiv/utils/UriUtils.hpp"
#include "cursiv/workspace/BuildOptions.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/DocumentBuilder.hpp"
#include "cursiv/workspace/DocumentFactory.hpp"
#include "cursiv/workspace/Documents.hpp"
#include "cursiv/workspace/TextDocument.hpp"

namespace cursiv::test {

namespace {

// One counter for the whole process, so two helpers never file two texts under
// one name.
std::atomic<unsigned> nextDocumentId{1};

}  // namespace

std::shared_ptr<Document> parseHelper(const CoreServices& services,
                                      std::string text,
                                      const ParseHelperOptions& options) {
  const SharedCoreServices& shared = services.shared();
  const LanguageMetaData& meta = services.languageMetaData;
  std::string uri = options.documentUri;
  if (uri.empty()) {
    uri = "file:///" + std::to_string(nextDocumentId.fetch_add(1));
    if (!meta.fileExtensions.empty())
      uri += normalizeExtension(meta.fileExtensions.front());
  }

  // Named by its language, which no other one claiming the URI can take.
  std::shared_ptr<Document> document = shared.documentFactory->fromTextDocument(
      TextDocument::create(std::move(uri), meta.languageId, 0, std::move(text)),
      kNoCancel);
  detail::build_documents(shared, {&document, 1}, options.build, kNoCancel);
  return document;
}

Disposable detail::documentDisposable(const CoreServices& services,
                                      std::shared_ptr<Document> document) {
  return Disposable([&shared = services.shared(), held = std::move(document)] {
    clearDocuments(shared, std::span(&held, 1));
  });
}

void detail::build_documents(
    const SharedCoreServices& shared,
    std::span<const std::shared_ptr<Document>> documents,
    const BuildOptions& options, const CancellationToken& cancel) {
  if (documents.empty()) return;
  std::vector<Document*> batch;
  batch.reserve(documents.size());
  bool built = false;
  const Disposable rollback([&] {
    if (!built) clearDocuments(shared, documents);
  });
  for (const auto& document : documents) {
    shared.documents->addDocument(document);
    batch.push_back(document.get());
  }
  shared.documentBuilder->build(batch, cancel, options);
  built = true;
}

std::shared_ptr<Document> parseDocument(const CoreServices& services,
                                        std::string text,
                                        const ParseHelperOptions& options) {
  std::shared_ptr<Document> document =
      parseHelper(services, std::move(text), options);
  if (!document->hasAst()) {
    clearDocuments(services, std::span(&document, 1));
    throw ExpectationError("cursiv: could not parse document");
  }
  return document;
}

std::string detail::tree_fault(const ParseResult& result,
                               std::string_view text) {
  if (!result.cst().hasEntry()) return "no tree";
  const auto tree = fuzzer::detail::CstInvariants{}.run(result.cst(), text);
  if (!tree.ok) return tree.why + " at record " + std::to_string(tree.at);
  if (result.accepted && result.value == nullptr)
    return "an accepted text without an AST";
  if (std::ranges::any_of(result.diagnostics, [&](const auto& d) {
        return d.begin > d.end || d.end > text.size();
      }))
    return "a diagnostic outside the text";
  return {};
}

ParseResult expectCleanParse(const Parser& parser, std::string_view text,
                             std::string_view message,
                             const std::source_location& at) {
  ParseResult result = parser.parse(text, cursiv::kNoCancel);
  constexpr std::string_view clean = "a clean parse";
  std::string found;
  const DefaultParserErrorMessageProvider words;
  for (const ParseDiagnostic& d : result.diagnostics)
    found += (found.empty() ? "offset " : "\noffset ") +
             std::to_string(d.begin) + ".." + std::to_string(d.end) + ": " +
             words.buildMessage(parser.getGrammar(), d, text);
  if (found.empty()) found = result ? clean : "a text without an AST";
  expectedFunction(found, clean, message, at);
  return result;
}

ParseResult expectValidTree(const Parser& parser, std::string_view text,
                            std::string_view message,
                            const std::source_location& at) {
  ParseResult result = parser.parse(text, cursiv::kNoCancel);
  constexpr std::string_view valid = "a tree over the text";
  const std::string fault = detail::tree_fault(result, text);
  expectedFunction(fault.empty() ? valid : fault, valid, message, at);
  return result;
}

void clearDocuments(
    const SharedCoreServices& shared,
    std::optional<std::span<const std::shared_ptr<Document>>> documents) {
  std::vector<std::shared_ptr<Document>> all;
  if (!documents) {
    all = shared.documents->all();
    documents = all;
  }
  std::vector<std::string_view> deleted;
  deleted.reserve(documents->size());
  for (const auto& document : *documents)
    if (document && shared.documents->getDocument(document->id) == document)
      deleted.emplace_back(document->uri);
  if (!deleted.empty())
    shared.documentBuilder->update({}, deleted, cursiv::kNoCancel);
}

void clearDocuments(
    const CoreServices& services,
    std::optional<std::span<const std::shared_ptr<Document>>> documents) {
  clearDocuments(services.shared(), documents);
}

}  // namespace cursiv::test
