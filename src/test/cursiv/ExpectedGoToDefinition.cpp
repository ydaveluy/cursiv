#include "cursiv/ExpectedGoToDefinition.hpp"

#include "cursiv/ExpectedBase.hpp"
#include "cursiv/RangeUtils.hpp"

namespace cursiv::test {

void expectGoToDefinition(const LspServices& services,
                          const ExpectedGoToDefinition& input,
                          const std::source_location& at) {
  std::visit(
      [&](const auto& ranges) {
        detail::check_marked(services, detail::baseOf(input), input.index,
                             ranges, detail::NavigationQuery::Definition, at);
      },
      input.rangeIndex);
}

}  // namespace cursiv::test
