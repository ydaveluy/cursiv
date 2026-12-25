#include "cursiv/ExpectedHighlight.hpp"

#include "cursiv/ExpectedBase.hpp"
#include "cursiv/RangeUtils.hpp"

namespace cursiv::test {

void expectHighlight(const LspServices& services,
                     const ExpectedHighlight& input,
                     const std::source_location& at) {
  detail::check_marked(services, detail::baseOf(input), input.index,
                       input.rangeIndex, detail::NavigationQuery::Highlights,
                       at);
}

}  // namespace cursiv::test
