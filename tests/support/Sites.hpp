// The reference sites of a document in the workspace language.
#pragma once

#include <cstddef>
#include <string>
#include <utility>

#include "cursiv/references/ScopeComputation.hpp"
#include "cursiv/services/CoreServices.hpp"
#include "cursiv/syntax-tree/DocumentReferences.hpp"
#include "cursiv/syntax-tree/ReferenceInfo.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/DocumentState.hpp"
#include "support/World.hpp"
#include "ws/generated/Workspace/Table.hpp"

namespace support {

// Takes an indexed document to `ComputedScopes` as a build does.
inline void compute_scopes(const cursiv::CoreServices& language,
                           cursiv::Document& document) {
  document.localSymbols = language.scopeComputation->collectLocalSymbols(
      document, cursiv::kNoCancel);
  document.parseResult.references->document = &document;
  document.state = cursiv::DocumentState::ComputedScopes;
}

// A document taken to `ComputedScopes`, where nothing is linked yet.
inline cursiv::Document* scoped(const cursiv::CoreServices& language,
                                std::string text) {
  cursiv::Document* const document =
      add(language.shared(),
          "file:///w/a" + language.languageMetaData.fileExtensions.front(),
          std::move(text));
  compute_scopes(language, *document);
  return document;
}

// A reference of a document in the workspace language, in document order.
inline cursiv::ReferenceInfo site(const cursiv::Document& document,
                                  std::size_t which = 0) {
  return ws::generated::Workspace::kAst.meta->referenceInfo(
      document.parseResult.references->handles[which]);
}

}  // namespace support
