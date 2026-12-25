#include "cursiv/parser/Parser.hpp"

#include <memory>
#include <stdexcept>
#include <string_view>
#include <utility>
#include <vector>

#include "cursiv/services/CoreServices.hpp"
#include "cursiv/syntax-tree/Cst.hpp"
#include "cursiv/syntax-tree/CstBuilder.hpp"
#include "cursiv/syntax-tree/SourceTranslation.hpp"

namespace cursiv {

void Parser::nextFeaturesAt(const Cst& cst, TextOffset at, TextOffset resume,
                            std::vector<NextFeature>& out,
                            const CancellationToken& cancelToken) const {
  out.clear();
  const SourceTranslation* const translation = cst.translation();
  if (translation == nullptr) {
    nextFeaturesInText(cst, at, resume, out, cancelToken);
    return;
  }
  throwIfCancelled(cancelToken);
  if (resume < at) return;
  // A caret strictly inside a replaced piece would split its spelling.
  const auto from = translation->translated(at);
  const auto to = at == resume ? from : translation->translated(resume);
  if (from.has_value() && to.has_value())
    nextFeaturesInText(CstBuilder::parsedCopy(cst, *translation, cancelToken),
                       *from, *to, out, cancelToken);
}

ParseResult parseDocumentText(const CoreServices& services,
                              std::string_view uri, std::string_view text,
                              const CancellationToken& cancelToken) {
  const Parser& parser = *services.parser;
  if (services.sourceTranslator == nullptr)
    return parser.parse(text, cancelToken);
  throwIfCancelled(cancelToken);
  // Both sides of the map are 32-bit offsets.
  if (text.size() > kMaxDocument)
    throw std::overflow_error(
        "cursiv: document exceeds the size limit, just under 4 GiB");
  SourceTranslation translation(text);
  services.sourceTranslator->translate(uri, text, translation, cancelToken);
  if (!translation.changed()) return parser.parse(text, cancelToken);
  translation.finish();
  // On the heap before the parse: the AST points into the text, and moving a
  // short string afterwards would move its bytes too.
  auto owned = std::make_unique<SourceTranslation>(std::move(translation));
  ParseResult result = parser.parse(owned->text(), cancelToken);
  result.bindTranslation(text, std::move(owned));
  return result;
}

}  // namespace cursiv
