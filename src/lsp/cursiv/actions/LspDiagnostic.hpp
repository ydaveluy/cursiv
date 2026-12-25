#pragma once

#include "cursiv/protocol/Types.hpp"

namespace cursiv {

struct Diagnostic;
struct Document;
class Documents;

// A diagnostic as the client reads it, at lines and columns. One about another
// document is placed by that document, and left out when none is held.
[[nodiscard]] lsp::Diagnostic toLsp(const Diagnostic& diagnostic,
                                    const Document& document,
                                    const Documents& documents);

}  // namespace cursiv
