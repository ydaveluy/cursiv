#pragma once

#include <utility>
#include <vector>

#include "cursiv/utils/macros.hpp"

namespace cursiv::detail {

template <class T>
CURSIV_COLD CURSIV_NOINLINE void append_grown(std::vector<T>& list,
                                              T&& element) {
  list.push_back(std::forward<T>(element));
}

// Adds an element to a list on a hot path: the growth stays out of the caller,
// and takes the element made so that the arguments stay in registers.
template <class T, class... Args>
CURSIV_ALWAYS_INLINE inline void append(std::vector<T>& list, Args&&... args) {
  if (list.size() != list.capacity()) [[likely]]
    list.emplace_back(std::forward<Args>(args)...);
  else
    append_grown(list, T(std::forward<Args>(args)...));
}

}  // namespace cursiv::detail
