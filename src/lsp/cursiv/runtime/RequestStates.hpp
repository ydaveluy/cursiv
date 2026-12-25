#pragma once

#include "cursiv/workspace/DocumentState.hpp"
#include "cursiv/workspace/ServiceRequirement.hpp"

namespace cursiv {

// The state each standard request waits for, in the order of the services
// reference. Read when a session starts.
struct RequestStates {
  ServiceRequirement completion = DocumentState::Linked;
  ServiceRequirement hover = DocumentState::Linked;
  ServiceRequirement definition = DocumentState::Linked;
  ServiceRequirement references =
      wholeWorkspace(DocumentState::IndexedReferences);
  ServiceRequirement documentHighlight =
      wholeWorkspace(DocumentState::IndexedReferences);
  // Rename and its preparation.
  ServiceRequirement rename = wholeWorkspace(DocumentState::IndexedReferences);
  ServiceRequirement documentSymbol = DocumentState::Parsed;
  ServiceRequirement foldingRange = DocumentState::Parsed;
  ServiceRequirement selectionRange = DocumentState::Parsed;
  // Full, range and delta.
  ServiceRequirement semanticTokens = DocumentState::Linked;
  // Fixes are offered for what validation found.
  ServiceRequirement codeAction = DocumentState::Validated;
  // Whole document, range and on type.
  ServiceRequirement formatting = DocumentState::Parsed;
  ServiceRequirement declaration = DocumentState::Linked;
  ServiceRequirement typeDefinition = DocumentState::Linked;
  // What implements what is read off the inverse index.
  ServiceRequirement implementation =
      wholeWorkspace(DocumentState::IndexedReferences);
  // Each hierarchy's preparation and its two expansions.
  ServiceRequirement callHierarchy =
      wholeWorkspace(DocumentState::IndexedReferences);
  ServiceRequirement typeHierarchy =
      wholeWorkspace(DocumentState::IndexedReferences);
  ServiceRequirement signatureHelp = DocumentState::IndexedReferences;
  ServiceRequirement inlayHint = DocumentState::IndexedReferences;
  ServiceRequirement documentLink = DocumentState::Parsed;
  // The colours, and the ways to write one.
  ServiceRequirement documentColor = DocumentState::Parsed;
  ServiceRequirement linkedEditingRange = DocumentState::Parsed;
  // A lens counts what the workspace points at, such as callers.
  ServiceRequirement codeLens =
      wholeWorkspace(DocumentState::IndexedReferences);
  // The edits before a save.
  ServiceRequirement willSave = DocumentState::Parsed;
  // Those on no document wait for the whole workspace. Search and resolve.
  DocumentState workspaceSymbol = DocumentState::IndexedContent;
  // The text behind a URI only the server knows.
  DocumentState textDocumentContent = DocumentState::Parsed;
  // The edits before files are created, renamed or deleted.
  DocumentState fileOperations = DocumentState::IndexedReferences;
};

}  // namespace cursiv
