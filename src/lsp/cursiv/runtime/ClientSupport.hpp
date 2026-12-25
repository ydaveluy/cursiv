#pragma once

#include "cursiv/protocol/Types.hpp"

namespace cursiv::detail {

// What the client reads and resolves, as its `initialize` says.
struct ClientSupport {
  bool definitionLinks = false;
  bool declarationLinks = false;
  bool typeDefinitionLinks = false;
  bool implementationLinks = false;
  bool hierarchicalSymbols = false;
  bool codeActionLiterals = false;
  bool markdownHover = false;
  bool markdownCompletion = false;
  // Edits name the version of the open document they were computed from.
  bool versionedEdits = false;
  // What the client asks for later; without it, the server resolves the
  // property before it answers.
  bool resolvesActionEdits = false;
  bool resolvesLensCommands = false;
  bool resolvesSymbolRanges = false;
};

[[nodiscard]] ClientSupport client_support(const lsp::InitializeParams& params);

}  // namespace cursiv::detail
