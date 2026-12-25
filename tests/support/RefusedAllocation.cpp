#include "support/RefusedAllocation.hpp"

#include <cstddef>
#include <cstdlib>
#include <new>

namespace {
thread_local int refuseAfter = -1;
thread_local bool refusedOne = false;
}  // namespace

namespace support {

void refuse_allocation(int after) {
  refusedOne = false;
  refuseAfter = after;
}

bool refusal_made() {
  refuseAfter = -1;
  return refusedOne;
}

}  // namespace support

#ifdef CURSIV_TEST_REFUSES_ALLOCATIONS
void* operator new(std::size_t size) {
  if (refuseAfter >= 0 && refuseAfter-- == 0) {
    refusedOne = true;
    throw std::bad_alloc();
  }
  if (void* p = std::malloc(size == 0 ? 1 : size)) return p;
  throw std::bad_alloc();
}
void* operator new[](std::size_t size) { return ::operator new(size); }
// The `nothrow` forms call the throwing one, as the standard library's do, so
// `delete` frees only memory this file allocated.
void* operator new(std::size_t size, const std::nothrow_t&) noexcept {
  try {
    return ::operator new(size);
  } catch (const std::bad_alloc&) {
    return nullptr;
  }
}
void* operator new[](std::size_t size, const std::nothrow_t&) noexcept {
  return ::operator new(size, std::nothrow);
}
void operator delete(void* p) noexcept {
  if (p != nullptr) std::free(p);
}
void operator delete[](void* p) noexcept { ::operator delete(p); }
void operator delete(void* p, std::size_t) noexcept { ::operator delete(p); }
void operator delete[](void* p, std::size_t) noexcept { ::operator delete(p); }
#endif
