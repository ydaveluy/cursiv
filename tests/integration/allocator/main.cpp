#include <cstdlib>

#include "cursiv/workspace/TextDocument.hpp"

#ifdef EXPECT_MIMALLOC
#include <mimalloc.h>
#endif

int main() {
  const auto document =
      cursiv::TextDocument::create("file:///test", "test", 1, "hello\n");
#ifdef EXPECT_MIMALLOC
  void* allocation = std::malloc(128);
  const bool owned = mi_any_heap_contains(allocation);
  std::free(allocation);
  if (!owned) return 1;
#endif
  return document.lineCount(cursiv::kNoCancel) == 2 ? 0 : 1;
}
