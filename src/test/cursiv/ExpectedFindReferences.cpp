#include "cursiv/ExpectedFindReferences.hpp"

#include <optional>

#include "cursiv/ExpectedBase.hpp"
#include "cursiv/RangeUtils.hpp"

namespace cursiv::test {

void expectFindReferences(const LspServices& services,
                          const ExpectedFindReferences& input,
                          const std::source_location& at) {
  detail::check_marked(services, detail::baseOf(input), std::nullopt, {},
                       input.includeDeclaration
                           ? detail::NavigationQuery::ReferencesWithDeclaration
                           : detail::NavigationQuery::References,
                       at);
}

}  // namespace cursiv::test
