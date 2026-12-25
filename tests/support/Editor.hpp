#pragma once

#include <algorithm>
#include <source_location>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "cursiv/ExpectedCompletion.hpp"
#include "cursiv/protocol/Messages.hpp"
#include "cursiv/protocol/Types.hpp"
#include "cursiv/runtime/LanguageServer.hpp"
#include "cursiv/services/LspServices.hpp"
#include "cursiv/services/SharedLspServices.hpp"
#include "cursiv/text/Position.hpp"

namespace lsp = cursiv::lsp;

namespace support {

// Opens `uri` on `text`, at version 1.
inline void open(cursiv::LanguageServer& server, std::string_view uri,
                 std::string_view languageId, std::string_view text) {
  lsp::DidOpenTextDocumentParams params;
  params.textDocument.uri = std::string(uri);
  params.textDocument.languageId = std::string(languageId);
  params.textDocument.version = 1;
  params.textDocument.text = std::string(text);
  server.didOpen(params);
}

// Replaces the whole text of `uri`, at `version`.
inline void change(cursiv::LanguageServer& server, std::string_view uri,
                   int version, std::string_view text) {
  lsp::DidChangeTextDocumentParams params;
  params.textDocument.uri = std::string(uri);
  params.textDocument.version = version;
  params.contentChanges.emplace_back(std::nullopt, std::string(text));
  server.didChange(params);
}

// The parameters of a request on `uri`, at `position` where it takes one.
template <class Params>
[[nodiscard]] Params on(std::string_view uri, cursiv::Position position = {}) {
  Params params;
  params.textDocument.uri = uri;
  if constexpr (requires { params.position; }) params.position = position;
  return params;
}

// Where the server leads a client that reads no link.
[[nodiscard]] inline std::vector<lsp::Location> locations(
    const lsp::DefinitionRequest::Result& answer) {
  return std::get<std::vector<lsp::Location>>(
      std::get<lsp::Definition>(answer.value()));
}

// The list at the `<|>` of `text`.
[[nodiscard]] inline lsp::CompletionList offered(
    const cursiv::LspServices& language, std::string text,
    const std::source_location& at = std::source_location::current()) {
  lsp::CompletionList list;
  cursiv::test::expectCompletion(
      language,
      cursiv::test::ExpectedCompletionCallback{
          .text = std::move(text),
          .assertion = [&](const lsp::CompletionList& found) { list = found; }},
      at);
  return list;
}

// Declares insert-and-replace support, without which no replace range is sent.
inline void take_both_ranges(const cursiv::SharedLspServices& shared) {
  lsp::InitializeParams params;
  params.capabilities.textDocument.emplace()
      .completion.emplace()
      .completionItem.emplace()
      .insertReplaceSupport = true;
  (void)shared.languageServer->initialize(params);
}

}  // namespace support
