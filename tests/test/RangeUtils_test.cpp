#include "cursiv/RangeUtils.hpp"

#include <cstddef>
#include <string>

#include "cursiv/Check.hpp"
#include "cursiv/protocol/Types.hpp"
#include "cursiv/text/Range.hpp"

namespace lsp = cursiv::lsp;

namespace ct = cursiv::test;

namespace {

void a_range_is_printed_and_compared() {
  CHECK(ct::rangeToString(cursiv::Range{{1, 2}, {3, 4}}) == "1:2--3:4");
  CHECK(ct::isRangeEqual(cursiv::Range{{1, 2}, {3, 4}},
                         cursiv::Range{{1, 2}, {3, 4}}));
  CHECK(!ct::isRangeEqual(cursiv::Range{{1, 2}, {3, 4}},
                          cursiv::Range{{1, 2}, {3, 5}}));
}

void edits_at_one_place_keep_their_order() {
  lsp::WorkspaceEdit samePosition;
  const auto uri = "file:///same.ws";
  auto& inserted = samePosition.changes.emplace()[uri];
  for (int i = 0; i < 32; ++i)
    inserted.emplace_back().newText = std::to_string(i);
  const auto ordered = ct::detail::editsFor(samePosition, uri);
  CHECK(ordered.size() == inserted.size());
  for (std::size_t i = 0; i < ordered.size(); ++i)
    CHECK(ordered[i].newText == std::to_string(i));
}

}  // namespace

int main() {
  a_range_is_printed_and_compared();
  edits_at_one_place_keep_their_order();
  return cursiv::test::report("RangeUtils_test");
}
