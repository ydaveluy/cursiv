#include "cursiv/workspace/DefaultDocuments.hpp"

#include <cassert>
#include <cstddef>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "cursiv/services/SharedCoreServices.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/utils/UriUtils.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/DocumentFactory.hpp"
#include "cursiv/workspace/DocumentId.hpp"
#include "cursiv/workspace/Documents.hpp"
#include "cursiv/workspace/IndexManager.hpp"
#include "cursiv/workspace/WorkspaceLock.hpp"

namespace cursiv {

namespace {

// A final slash is no second document: both URI indexes are keyed without it.
std::string_view document_key(std::string_view canonical) noexcept {
  return canonical.ends_with('/') ? canonical.substr(0, canonical.size() - 1)
                                  : canonical;
}

}  // namespace

const DefaultDocuments::Row* DefaultDocuments::row(
    DocumentId id) const noexcept {
  const auto index = static_cast<std::size_t>(id);
  return id == kNoDocument || index >= _rows.size() ? nullptr : &_rows[index];
}

DocumentId DefaultDocuments::getDocumentId(std::string_view uri) const {
  const std::string canonical = normalizeUri(uri);
  const auto it = _byUri.find(document_key(canonical));
  return it == _byUri.end() ? kNoDocument : it->second;
}

DocumentId DefaultDocuments::getOrCreateDocumentId(std::string_view uri) {
  std::string canonical = normalizeUri(uri);
  const std::size_t key = document_key(canonical).size();
  if (const auto it = _byUri.find(std::string_view(canonical).substr(0, key));
      it != _byUri.end())
    return it->second;
  // The last value is `kNoDocument`: an id is refused before it is made, and
  // none is ever handed out twice.
  if (_rows.size() >= static_cast<std::size_t>(kNoDocument))
    throw DocumentStoreError("cursiv: the store has no document id left");
  const auto id = static_cast<DocumentId>(_rows.size());
  _rows.emplace_back(canonical, nullptr);
  canonical.resize(key);
  try {
    _byUri.try_emplace(std::move(canonical), id);
  } catch (...) {
    _rows.pop_back();
    throw;
  }
  return id;
}

std::string DefaultDocuments::getDocumentUri(DocumentId id) const {
  const Row* const r = row(id);
  return r == nullptr ? std::string{} : r->uri;
}

void DefaultDocuments::addDocument(std::shared_ptr<Document> document) {
  if (document == nullptr) return;
  const DocumentId id = getOrCreateDocumentId(document->uri);
  Row& target = _rows[static_cast<std::size_t>(id)];
  if (target.document != nullptr)
    throw DocumentStoreError("cursiv: a document with the URI '" +
                             document->uri + "' is already present");
  // Indexed before it is held: a refused allocation leaves it in neither.
  _byFolder.try_emplace(std::string(document_key(target.uri)), id);
  document->id = id;
  target.document = std::move(document);
}

bool DefaultDocuments::hasDocument(std::string_view uri) const {
  return getDocument(uri) != nullptr;
}

std::shared_ptr<Document> DefaultDocuments::getDocument(
    std::string_view uri) const {
  return getDocument(getDocumentId(uri));
}

std::shared_ptr<Document> DefaultDocuments::getDocument(DocumentId id) const {
  const Row* const r = row(id);
  return r == nullptr ? nullptr : r->document;
}

std::shared_ptr<Document> DefaultDocuments::deleteDocument(DocumentId id) {
  const auto index = static_cast<std::size_t>(id);
  if (id == kNoDocument || index >= _rows.size() ||
      _rows[index].document == nullptr)
    return nullptr;
#ifndef NDEBUG
  // Catches the use-after-free `Documents::deleteDocument` warns about: a
  // dependent's resolved reference into `id`, left by a caller that bypassed
  // `DocumentBuilder::update`, would otherwise dangle silently.
  const DocumentId self[] = {id};
  const bool unreferenced = _shared.indexManager->visitElements(
      nullptr, self, [&](const AstNodeDescription& symbol) {
        return _shared.indexManager->visitReferences(
            {id, symbol.symbolId}, kNoCancel,
            [](const ReferenceDescription&) { return false; });
      });
  assert(unreferenced &&
         "deleteDocument: still referenced by an indexed dependent -- "
         "purge indexes and unlink dependents first (DocumentBuilder::"
         "update), or clear the reference before deleting directly");
#endif
  // The row stays, so the id still names its URI.
  _byFolder.erase(_byFolder.find(document_key(_rows[index].uri)));
  return std::exchange(_rows[index].document, nullptr);
}

std::shared_ptr<Document> DefaultDocuments::deleteDocument(
    std::string_view uri) {
  return deleteDocument(getDocumentId(uri));
}

std::vector<std::shared_ptr<Document>> DefaultDocuments::getDocuments(
    std::string_view folderUri) const {
  std::vector<std::shared_ptr<Document>> documents;
  const auto add = [&](DocumentId id) {
    documents.push_back(_rows[static_cast<std::size_t>(id)].document);
  };
  std::string folder(document_key(normalizeUri(folderUri)));
  if (const auto own = _byFolder.find(folder); own != _byFolder.end())
    add(own->second);
  // What is under its path is one run of the map. `mem:/` also starts the URIs
  // of every `mem://host`, which it does not contain.
  if (const auto end = folder.find_first_of("?#"); end != std::string::npos)
    folder = document_key(std::string_view(folder).substr(0, end));
  folder += '/';
  for (auto at = _byFolder.lower_bound(folder);
       at != _byFolder.end() && at->first.starts_with(folder); ++at)
    if (at->first[folder.size()] != '/' || containsUri(folder, at->first))
      add(at->second);
  return documents;
}

void DefaultDocuments::visit(Visitor visitor) const {
  for (const Row& row : _rows)
    if (row.document != nullptr) visitor(row.document);
}

std::shared_ptr<Document> DefaultDocuments::createDocument(
    std::string_view uri, std::string text, const CancellationToken& token) {
  std::shared_ptr<Document> document =
      _shared.documentFactory->fromString(std::move(text), uri, token);
  addDocument(document);
  return document;
}

std::shared_ptr<Document> DefaultDocuments::getOrCreateDocument(
    std::string_view uri, const CancellationToken& token) {
  assert(!_shared.workspaceLock->readsAllowed() &&
         "getOrCreateDocument changes the store: a write calls it before its "
         "build, never in a phase");
  if (std::shared_ptr<Document> held = getDocument(uri)) return held;
  std::shared_ptr<Document> document =
      _shared.documentFactory->fromUri(uri, token);
  addDocument(document);
  return document;
}

}  // namespace cursiv
