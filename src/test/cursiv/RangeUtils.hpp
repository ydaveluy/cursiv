// Comparing and printing the one unit every published span is stated in, and
// the conversions the checks make: a marked pair of offsets is an expectation,
// a provider answers in lines and columns, an edit is filed by document.
#pragma once

#include <cstddef>
#include <optional>
#include <source_location>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "cursiv/ExpectedBase.hpp"
#include "cursiv/protocol/Types.hpp"
#include "cursiv/text/Range.hpp"
#include "cursiv/text/TextEdit.hpp"
#include "cursiv/text/TextOffset.hpp"
#include "cursiv/utils/Cancellation.hpp"

namespace cursiv {
struct Document;
struct LspServices;
}  // namespace cursiv

namespace cursiv::test {

[[nodiscard]] bool isRangeEqual(const Range& lhs, const Range& rhs);

[[nodiscard]] std::string rangeToString(const Range& range);

// The document's text once a client has applied `edits` to it.
[[nodiscard]] std::string applyEdits(const Document& document,
                                     std::span<const TextEdit> edits);

namespace detail {

[[nodiscard]] Range markedRange(const Document& document,
                                const std::pair<TextOffset, TextOffset>& span);

enum class NavigationQuery {
  Definition,
  Declaration,
  Implementation,
  TypeDefinition,
  References,
  ReferencesWithDeclaration,
  Highlights
};

void sort_locations(std::vector<lsp::Location>& locations);
// The expected locations are sorted once for every queried caret.
void check_navigation(const LspServices& services, const Document& document,
                      TextOffset caret, NavigationQuery query,
                      std::span<const lsp::Location> expected,
                      const CancellationToken& cancel,
                      const std::source_location& at, bool ordered = false,
                      bool fullRange = false);

// Which marked ranges a check expects: all of them, one, or a list.
using MarkedRanges =
    std::variant<std::monostate, std::size_t, std::vector<std::size_t>>;

// What `query` answers at the marker `caret` of a new document, or at each of
// them in turn without one.
void check_marked(const LspServices& services, const ExpectedBase& input,
                  std::optional<std::size_t> caret, const MarkedRanges& ranges,
                  NavigationQuery query, const std::source_location& at);

// The check three providers make on a span they answered with, and the sentence
// it fails by.
void expectSameRange(const Range& actual, const Range& expected,
                     const std::source_location& at);

// The text edits `edit` files under `uri`, sorted by position: from its
// `documentChanges` when it has them, as a client that reads them does.
[[nodiscard]] std::vector<TextEdit> editsFor(const lsp::WorkspaceEdit& edit,
                                             std::string_view uri);

}  // namespace detail

}  // namespace cursiv::test
