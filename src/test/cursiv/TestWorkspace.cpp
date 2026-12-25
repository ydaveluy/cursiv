#include "cursiv/TestWorkspace.hpp"

#include <algorithm>
#include <cstdint>
#include <limits>
#include <map>
#include <optional>
#include <source_location>
#include <utility>

#include "cursiv/ExpectFunction.hpp"
#include "cursiv/ExpectationError.hpp"
#include "cursiv/ParseHelper.hpp"
#include "cursiv/RangeUtils.hpp"
#include "cursiv/navigation/RenameProvider.hpp"
#include "cursiv/rpc/RequestError.hpp"
#include "cursiv/semantic/InlayHintProvider.hpp"
#include "cursiv/semantic/SignatureHelpProvider.hpp"
#include "cursiv/services/LspServices.hpp"
#include "cursiv/text/FiledEdits.hpp"
#include "cursiv/text/Range.hpp"
#include "cursiv/utils/UriUtils.hpp"
#include "cursiv/workspace/DocumentBuilder.hpp"
#include "cursiv/workspace/DocumentFactory.hpp"
#include "cursiv/workspace/Documents.hpp"

namespace cursiv::test {
namespace {
const NamedMarker& unique_marker(const MarkedDocument& file,
                                 std::string_view label, bool caretOnly) {
  const NamedMarker* found = nullptr;
  for (const auto& m : file.markers) {
    if (m.label != label || (caretOnly && !m.caret)) continue;
    if (found)
      throw ExpectationError("ambiguous marker '" + std::string(label) +
                             "' in " + file.document->uri);
    found = &m;
  }
  if (!found)
    throw ExpectationError("missing marker '" + std::string(label) + "' in " +
                           file.document->uri);
  return *found;
}

void append_targets(const MarkedDocument& file, std::string_view label,
                    std::vector<lsp::Location>& targets) {
  const auto uri = file.document->uri;
  for (const auto& m : file.markers)
    if (!m.caret && m.label == label)
      targets.push_back({uri, file.document->textDocument().rangeAt(
                                  m.range.begin, m.range.end, kNoCancel)});
}

const LspServices& editor(const Document& doc) {
  const auto* services = dynamic_cast<const LspServices*>(doc.language);
  if (!services) throw ExpectationError("no editor services for " + doc.uri);
  return *services;
}
}  // namespace

TextRange MarkedDocument::range(std::string_view label) const {
  return unique_marker(*this, label, false).range;
}
Range MarkedDocument::lspRange(std::string_view label) const {
  const auto [begin, end] = range(label);
  return document->textDocument().rangeAt(begin, end, kNoCancel);
}

std::optional<lsp::SignatureHelp> MarkedDocument::signatureHelp(
    std::string_view label, const CancellationToken& cancel,
    std::optional<lsp::SignatureHelpContext> context) const {
  const auto& provider = detail::required(
      editor(*document).signatureHelpProvider, "signature help");
  lsp::SignatureHelpParams params;
  params.textDocument.uri = document->uri;
  params.position =
      document->textDocument().positionAt(range(label).begin, cancel);
  params.context = std::move(context);
  return provider.provideSignatureHelp(*document, params, cancel);
}
std::vector<lsp::InlayHint> MarkedDocument::inlayHints(
    std::string_view label, const CancellationToken& cancel) const {
  const auto& provider =
      detail::required(editor(*document).inlayHintProvider, "inlay hint");
  return provider.getInlayHints(*document, lspRange(label), cancel);
}
std::vector<std::shared_ptr<Document>> TestWorkspace::parse(
    std::span<const TestFile> files, const CancellationToken& cancel,
    const BuildOptions& options, const MarkerSyntax& syntax,
    const std::source_location& at) {
  decltype(_documents) added;
  std::map<std::string, Change, std::less<>> replaced;
  std::vector<std::shared_ptr<Document>> batch, created;
  batch.reserve(files.size());
  for (const auto& input : files) {
    throwIfCancelled(cancel);
    const auto uri = normalizeUri(input.uri);
    if (uri.empty()) throw ExpectationError("a fixture file needs a URI");
    if (added.contains(uri) || replaced.contains(uri))
      throw ExpectationError("duplicate fixture URI: " + uri);
    std::vector<NamedMarker> markers;
    auto text = extractMarkers(input.text, markers, syntax, at);
    const auto textDocument = [&](std::int32_t version) {
      return TextDocument::create(uri, std::string(input.languageId), version,
                                  std::move(text));
    };
    if (_documents.contains(uri)) {
      batch.push_back(this->at(uri).document);
      replaced.try_emplace(
          uri, textDocument(batch.back()->textDocument().version() + 1),
          std::move(markers));
      continue;
    }
    batch.push_back(_shared.documentFactory->create(textDocument(0)));
    batch.back()->isOpen = true;
    created.push_back(batch.back());
    added.try_emplace(uri, batch.back(), std::move(markers));
  }
  detail::build_documents(_shared, created, options, cancel);
  _documents.merge(added);
  if (replaced.empty()) return batch;
  replaceTexts(std::move(replaced), cancel);
  std::vector<Document*> built;
  built.reserve(batch.size());
  for (const auto& document : batch) built.push_back(document.get());
  _shared.documentBuilder->build(built, cancel, options);
  return batch;
}

void TestWorkspace::replaceTexts(
    std::map<std::string, Change, std::less<>> changes,
    const CancellationToken& cancel) {
  std::vector<std::string_view> changed;
  changed.reserve(changes.size());
  for (auto& [uri, change] : changes) {
    auto& file = _documents.at(uri);
    _shared.documentFactory->attachTextDocument(*file.document,
                                                std::move(change.text));
    file.markers = std::move(change.markers);
    changed.push_back(uri);
  }
  _shared.documentBuilder->update(changed, {}, cancel);
}

const MarkedDocument& TestWorkspace::at(std::string_view uri) const {
  const auto it = _documents.find(normalizeUri(uri));
  if (it == _documents.end() ||
      _shared.documents->getDocument(it->second.document->id) !=
          it->second.document)
    throw ExpectationError("unknown fixture document: " + std::string(uri));
  return it->second;
}

void TestWorkspace::clear() {
  std::vector<std::shared_ptr<Document>> held;
  for (const auto& [uri, file] : _documents) held.push_back(file.document);
  clearDocuments(_shared, held);
  _documents.clear();
}

void TestWorkspace::expectTargets(std::string_view uri, std::string_view label,
                                  detail::NavigationQuery query, bool fullRange,
                                  const CancellationToken& cancel,
                                  const std::source_location& at) const {
  detail::run_check(at, [&] {
    const auto& source = this->at(uri);
    const auto caret = unique_marker(source, label, true).range.begin;
    std::vector<lsp::Location> expected;
    for (const auto& [targetUri, file] : _documents) {
      if (_shared.documents->getDocument(file.document->id) != file.document)
        throw ExpectationError("stale fixture document: " + targetUri);
      append_targets(file, label, expected);
    }
    detail::sort_locations(expected);
    detail::check_navigation(editor(*source.document), *source.document, caret,
                             query, expected, cancel, at, false, fullRange);
  });
}

void TestWorkspace::expectDefinition(std::string_view uri,
                                     std::string_view label,
                                     const CancellationToken& cancel,
                                     bool fullRange,
                                     const std::source_location& at) const {
  expectTargets(uri, label, detail::NavigationQuery::Definition, fullRange,
                cancel, at);
}
void TestWorkspace::expectDeclaration(std::string_view uri,
                                      std::string_view label,
                                      const CancellationToken& cancel,
                                      bool fullRange,
                                      const std::source_location& at) const {
  expectTargets(uri, label, detail::NavigationQuery::Declaration, fullRange,
                cancel, at);
}
void TestWorkspace::expectImplementation(std::string_view uri,
                                         std::string_view label,
                                         const CancellationToken& cancel,
                                         bool fullRange,
                                         const std::source_location& at) const {
  expectTargets(uri, label, detail::NavigationQuery::Implementation, fullRange,
                cancel, at);
}
void TestWorkspace::expectTypeDefinition(std::string_view uri,
                                         std::string_view label,
                                         const CancellationToken& cancel,
                                         bool fullRange,
                                         const std::source_location& at) const {
  expectTargets(uri, label, detail::NavigationQuery::TypeDefinition, fullRange,
                cancel, at);
}
void TestWorkspace::expectReferences(std::string_view uri,
                                     std::string_view label,
                                     const CancellationToken& cancel,
                                     bool includeDeclaration,
                                     const std::source_location& at) const {
  expectTargets(uri, label,
                includeDeclaration
                    ? detail::NavigationQuery::ReferencesWithDeclaration
                    : detail::NavigationQuery::References,
                false, cancel, at);
}

void TestWorkspace::rename(std::string_view uri, std::string_view label,
                           std::string_view newName,
                           const CancellationToken& cancel,
                           const std::source_location& at) {
  detail::run_check(at, [&] { applyRename(uri, label, newName, cancel); });
}

void TestWorkspace::applyRename(std::string_view uri, std::string_view label,
                                std::string_view newName,
                                const CancellationToken& cancel) {
  const auto& source = at(uri);
  const auto& provider =
      detail::required(editor(*source.document).renameProvider, "rename");
  const auto pos = source.document->textDocument().positionAt(
      source.range(label).begin, cancel);
  std::optional<lsp::WorkspaceEdit> edit;
  try {
    edit = provider.rename(*source.document, pos, newName, cancel);
  } catch (const RequestError& refusal) {
    throw ExpectationError(refusal.what());
  }
  if (!edit)
    throw ExpectationError("nothing to rename in " + source.document->uri);

  std::map<std::string, Change, std::less<>> staged;
  const auto prepare = [&](const std::string& target,
                           const std::vector<TextEdit>& edits,
                           std::optional<std::int32_t> version) {
    const auto& file = at(target);
    auto [it, first] = staged.try_emplace(file.document->uri);
    auto& change = it->second;
    const TextDocument& before =
        first ? file.document->textDocument() : change.text;
    if (version && *version != before.version())
      throw ExpectationError("stale rename edit for " + file.document->uri);
    if (before.version() == std::numeric_limits<std::int32_t>::max())
      throw ExpectationError("document version exhausted in " +
                             file.document->uri);
    if (first) change.markers = file.markers;
    if (edits.empty())
      throw ExpectationError("rename returned an empty edit for " +
                             file.document->uri);
    struct Span {
      TextOffset begin, end;
      std::int64_t length, delta;
    };
    std::vector<Span> spans;
    for (const auto& [range, newText] : edits) {
      const auto begin = before.offsetAt(range.start, cancel),
                 end = before.offsetAt(range.end, cancel);
      if (begin > end || before.positionAt(begin, cancel) != range.start ||
          before.positionAt(end, cancel) != range.end)
        throw ExpectationError("invalid rename range in " + file.document->uri);
      spans.push_back(
          {begin, end, static_cast<std::int64_t>(newText.size()), 0});
    }
    auto after = TextDocument::create(
        file.document->uri, std::string(before.languageId()),
        before.version() + 1, TextDocument::applyEdits(before, edits, cancel));
    std::ranges::stable_sort(spans, {}, &Span::begin);
    std::int64_t delta = 0;
    for (auto& span : spans) {
      span.delta = delta;
      delta += span.length - (span.end - span.begin);
    }
    const auto shift = [&](TextOffset offset) -> TextOffset {
      auto it = std::ranges::lower_bound(spans, offset, {}, &Span::begin);
      if (it == spans.begin()) return offset;
      const auto& prev = *std::prev(it);
      const auto distance = static_cast<std::int64_t>(offset) - prev.begin;
      const auto inside = offset < prev.end ? std::min(distance, prev.length)
                                            : prev.length + offset - prev.end;
      return static_cast<TextOffset>(prev.begin + prev.delta + inside);
    };
    for (auto& m : change.markers)
      m.range = {shift(m.range.begin), shift(m.range.end)};
    change.text = std::move(after);
  };
  if (edit->documentChanges) {
    for (const auto& entry : *edit->documentChanges) {
      const auto* text = std::get_if<lsp::TextDocumentEdit>(&entry);
      if (!text) throw ExpectationError("rename returned a file operation");
      std::vector<TextEdit> edits;
      for (const auto& item : text->edits) {
        auto plain = cursiv::detail::plain_edit(item);
        if (!plain)
          throw ExpectationError("expected a plain text edit in rename");
        edits.push_back(*std::move(plain));
      }
      prepare(text->textDocument.uri, edits, text->textDocument.version);
    }
  } else if (edit->changes) {
    for (const auto& [target, edits] : *edit->changes)
      prepare(target, edits, std::nullopt);
  }
  if (staged.empty())
    throw ExpectationError("rename returned no document edits");
  throwIfCancelled(cancel);
  replaceTexts(std::move(staged), cancel);
}

}  // namespace cursiv::test
