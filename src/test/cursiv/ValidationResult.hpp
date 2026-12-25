// What one validated text left behind: the findings and the document they were
// measured in. Destroying or disposing the result removes the document from the
// workspace, which ends the checks on it.
#pragma once

#include <memory>
#include <vector>

#include "cursiv/Disposable.hpp"
#include "cursiv/validation/Diagnostic.hpp"

namespace cursiv {
struct Document;
}  // namespace cursiv

namespace cursiv::test {

struct ValidationResult : Disposable {
  std::vector<Diagnostic> diagnostics;
  std::shared_ptr<Document> document;
};

}  // namespace cursiv::test
