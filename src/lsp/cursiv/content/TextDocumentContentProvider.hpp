#pragma once

#include <optional>
#include <span>
#include <string>
#include <string_view>

#include "cursiv/protocol/Types.hpp"
#include "cursiv/utils/Cancellation.hpp"

// `workspace/textDocumentContent`: the text behind a URI the client cannot
// read itself. Announced at initialize only when installed.

namespace cursiv {

class TextDocumentContentProvider {
 public:
  virtual ~TextDocumentContentProvider() noexcept = default;

  // The URI schemes this provider answers for; advertised at initialize.
  [[nodiscard]] virtual std::span<const std::string> schemes()
      const noexcept = 0;

  // The text behind the URI, or nothing when the scheme or the document is
  // unknown. The server calls it once the workspace reaches
  // `RequestStates::textDocumentContent`.
  [[nodiscard]] virtual std::optional<lsp::TextDocumentContentResult>
  provideTextDocumentContent(const lsp::TextDocumentContentParams&,
                             const CancellationToken&) const = 0;
};

namespace detail {

// Whether `content` serves a URI: such a document lives in the server, with no
// file behind it.
[[nodiscard]] bool isServed(const TextDocumentContentProvider* content,
                            std::string_view uri);

}  // namespace detail

}  // namespace cursiv
