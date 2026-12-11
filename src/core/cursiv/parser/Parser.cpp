#include "cursiv/parser/Parser.hpp"

#include <cassert>
#include <memory>
#include <stdexcept>
#include <utility>
#include <vector>

#include "cursiv/syntax-tree/Cst.hpp"
#include "cursiv/syntax-tree/CstBuilder.hpp"
#include "cursiv/syntax-tree/SourceTranslation.hpp"

namespace cursiv {
namespace {

// A tree holds one translation, and its AST points into that text: binding a
// second would free it.
constexpr const char* kNested =
    "cursiv: translatingParser over a parser that already translates; "
    "compose the phases in one translator";

class TranslatingParser final : public Parser {
 public:
  TranslatingParser(std::unique_ptr<const Parser> parser,
                    SourceTranslator translate)
      : _parser(std::move(parser)), _translate(translate) {
    assert(_parser != nullptr && _translate != nullptr);
  }

  const Grammar& getGrammar() const noexcept override {
    return _parser->getGrammar();
  }

  ParseResult parse(std::string_view text,
                    const CancellationToken& cancelToken) const override {
    throwIfCancelled(cancelToken);
    // Both sides of the map are 32-bit offsets.
    if (text.size() > kMaxDocument)
      throw std::overflow_error(
          "cursiv: document exceeds the size limit, just under 4 GiB");
    SourceTranslation translation(text);
    _translate(text, translation);
    if (!translation.changed()) return _parser->parse(text, cancelToken);
    translation.finish();
    // On the heap before the parse: the AST points into the text, and moving a
    // short string afterwards would move its bytes too.
    auto owned = std::make_unique<SourceTranslation>(std::move(translation));
    ParseResult result = _parser->parse(owned->text(), cancelToken);
    // A parser in between hid the inner translation from the wrap.
    if (result.cst().translation() != nullptr)
      throw std::invalid_argument(kNested);
    result.bindTranslation(text, std::move(owned));
    return result;
  }

  void nextFeaturesAt(const Cst& cst, TextOffset at, TextOffset resume,
                      std::vector<NextFeature>& out,
                      const CancellationToken& cancelToken) const override {
    const SourceTranslation* const translation = cst.translation();
    if (translation == nullptr)
      return _parser->nextFeaturesAt(cst, at, resume, out, cancelToken);
    throwIfCancelled(cancelToken);
    if (resume < at) return;
    // A caret strictly inside a replaced piece would split its spelling.
    const auto from = translation->translated(at);
    const auto to = at == resume ? from : translation->translated(resume);
    if (from.has_value() && to.has_value())
      _parser->nextFeaturesAt(CstBuilder::parsedCopy(cst, *translation, cancelToken),
                              *from, *to, out, cancelToken);
  }

 private:
  std::unique_ptr<const Parser> _parser;
  SourceTranslator _translate;
};

}  // namespace

std::unique_ptr<const Parser> translatingParser(
    std::unique_ptr<const Parser> parser, SourceTranslator translate) {
  if (dynamic_cast<const TranslatingParser*>(parser.get()) != nullptr)
    throw std::invalid_argument(kNested);
  return std::make_unique<const TranslatingParser>(std::move(parser),
                                                   translate);
}

}  // namespace cursiv
