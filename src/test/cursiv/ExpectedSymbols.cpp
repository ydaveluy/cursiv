#include "cursiv/ExpectedSymbols.hpp"

#include <memory>
#include <source_location>
#include <string>
#include <variant>
#include <vector>

#include "cursiv/ExpectFunction.hpp"
#include "cursiv/ExpectationError.hpp"
#include "cursiv/ExpectedBase.hpp"
#include "cursiv/ParseHelper.hpp"
#include "cursiv/ReplacedIndices.hpp"
#include "cursiv/protocol/Types.hpp"
#include "cursiv/services/LspServices.hpp"
#include "cursiv/symbols/DocumentSymbolProvider.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/workspace/Document.hpp"

namespace cursiv::test {

void expectSymbols(const LspServices& services, const ExpectedSymbols& input,
                   const std::source_location& at) {
  detail::run_check(at, [&] {
    const auto* const callback = std::get_if<ExpectedSymbolsCallback>(&input);
    if (callback && !callback->assertion)
      throw ExpectationError("a callback check needs an assertion");
    const ExpectedBase base = detail::baseOf(input);
    const std::shared_ptr<Document> document = parseDocument(
        services, replaceIndices(base, at).output, base.parseOptions);
    const Disposable cleanup = detail::documentDisposable(services, document);
    const std::vector<lsp::DocumentSymbol> symbols =
        detail::required(services.documentSymbolProvider, "symbol")
            .getSymbols(*document, kNoCancel);
    if (callback) {
      callback->assertion(symbols);
      return;
    }

    const auto& expected = std::get<ExpectedSymbolsList>(input);
    std::vector<std::string> actual;
    actual.reserve(symbols.size());
    for (const lsp::DocumentSymbol& symbol : symbols)
      actual.push_back(expected.symbolToString ? expected.symbolToString(symbol)
                                               : symbol.name);

    detail::expectedItems(actual, expected.expectedSymbols,
                          "expected " +
                              std::to_string(expected.expectedSymbols.size()) +
                              " but found " + std::to_string(symbols.size()) +
                              " symbols in document",
                          at);
  });
}

}  // namespace cursiv::test
