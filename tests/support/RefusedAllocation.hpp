// One allocation made to fail, in a test linked with `RefusedAllocation.cpp`.
#pragma once

namespace support {

// Fails one allocation on the calling thread, after `after` others. Where the
// global allocator is not the test's own, nothing fails.
void refuse_allocation(int after);

// Whether the requested failure happened; the request is cleared either way.
bool refusal_made();

}  // namespace support
