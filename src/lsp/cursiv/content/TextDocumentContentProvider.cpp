#include "cursiv/content/TextDocumentContentProvider.hpp"

#include <algorithm>
#include <cstddef>
#include <string>
#include <string_view>

#include "cursiv/utils/CaseFold.hpp"

namespace cursiv::detail {

bool isServed(const TextDocumentContentProvider* content,
              std::string_view uri) {
  if (content == nullptr) return false;
  const std::size_t colon = uri.find(':');
  const std::string_view scheme =
      uri.substr(0, colon == std::string_view::npos ? 0 : colon);
  return !scheme.empty() &&
         std::ranges::any_of(content->schemes(), [&](const std::string& own) {
           return foldedEqual(own, scheme);
         });
}

}  // namespace cursiv::detail
