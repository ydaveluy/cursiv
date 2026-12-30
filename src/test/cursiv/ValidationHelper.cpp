#include "cursiv/ValidationHelper.hpp"

#include <memory>
#include <source_location>
#include <string>
#include <utility>

#include "cursiv/ExpectDiagnosticOptions.hpp"
#include "cursiv/ExpectFunction.hpp"
#include "cursiv/ParseHelper.hpp"
#include "cursiv/services/CoreServices.hpp"
#include "cursiv/workspace/Document.hpp"

namespace cursiv::test {

ValidationResult validationHelper(const CoreServices& services,
                                  std::string text,
                                  const ValidationHelperOptions& options,
                                  const std::source_location& at) {
  // `BuildOptions::validation` is already true by default, so the checks run
  // unless the caller said otherwise.
  const std::shared_ptr<Document> document =
      parseHelper(services, std::move(text), options.parseOptions);

  Disposable added = detail::documentDisposable(services, document);
  if (options.failOnParsingErrors &&
      (!document->parseResult || document->parseRecovered()))
    expectedFunction(
        "syntax errors", "clean parse",
        document->uri + '\n' + printDiagnostics(document->diagnostics), at);
  auto diagnostics = document->diagnostics;
  return {std::move(added), std::move(diagnostics), document};
}

}  // namespace cursiv::test
