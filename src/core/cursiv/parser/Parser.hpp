#pragma once

#include <string_view>
#include <vector>

#include "cursiv/grammar/Grammar.hpp"
#include "cursiv/grammar/NextFeature.hpp"
#include "cursiv/syntax-tree/ParseResult.hpp"
#include "cursiv/text/TextOffset.hpp"
#include "cursiv/utils/Cancellation.hpp"

// Language services use this interface to parse without naming the grammar
// type.

namespace cursiv {

struct CoreServices;

class Parser {
 public:
  virtual ~Parser() noexcept = default;

  // The grammar the element ids of a result refer to. The entry rule is the
  // grammar's `entry`, fixed when the parser is generated.
  [[nodiscard]] virtual const Grammar& getGrammar() const noexcept = 0;

  // The result does not own `text`: the AST's views point into it, so it must
  // outlive the result. Only the view's bytes are read; NULs are content.
  [[nodiscard]] virtual ParseResult parse(
      std::string_view text, const CancellationToken& cancelToken) const = 0;
  // A temporary that owns its text is refused where it is written: it dies at
  // the end of the expression, and the tree would view it. It wins the overload
  // as an exact match.
  template <detail::owning_text_rvalue S>
  ParseResult parse(S&&, const CancellationToken&) const {
    detail::refuse_owning_bind<S>();
    return {};
  }

  // Sets `out` to what may be written at `at`, where the document's text
  // resumes at `resume` (`at == resume` for an insertion). The offsets are the
  // document's, in a tree read through a translation too.
  void nextFeaturesAt(const Cst& cst, TextOffset at, TextOffset resume,
                      std::vector<NextFeature>& out,
                      const CancellationToken& cancelToken) const;

 protected:
  // The same at the offsets of the text the parser read, from the element ids
  // the engine wrote, into an empty `out`. None by default; an engine's answer
  // throws `OperationCancelled` on a stop.
  virtual void nextFeaturesInText(
      const Cst&, TextOffset, TextOffset, std::vector<NextFeature>&,
      const CancellationToken& /*cancelToken*/) const {}
};

// The tree of `text` read as the document at `uri`: through the language's
// `sourceTranslator` when it has one, with every offset the document's. The
// result views `text`, so it must outlive the result.
[[nodiscard]] ParseResult parseDocumentText(
    const CoreServices& services, std::string_view uri, std::string_view text,
    const CancellationToken& cancelToken);
// A temporary that owns its text is refused, as by `Parser::parse`.
template <detail::owning_text_rvalue S>
ParseResult parseDocumentText(const CoreServices&, std::string_view, S&&,
                              const CancellationToken&) {
  detail::refuse_owning_bind<S>();
  return {};
}

}  // namespace cursiv
