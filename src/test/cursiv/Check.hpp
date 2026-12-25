// What a lane is written with: two assertions, the counter they feed, the
// verdict `main` returns, and the whole-file read a corpus needs.
#pragma once

#include <cstdio>
#include <string>

// Variadic, so a condition may spell a template-id: `CHECK(f<A, B>())` hands
// the macro two arguments, and one parameter would reject it.
#define CHECK(...)                                                      \
  do {                                                                  \
    if (!(__VA_ARGS__))                                                 \
      ::cursiv::test::detail::failed(__FILE__, __LINE__, #__VA_ARGS__); \
  } while (0)

// The same, then returns: what follows needs the condition. For a function
// that returns `void`.
#define REQUIRE(...)                                                    \
  do {                                                                  \
    if (!(__VA_ARGS__)) {                                               \
      ::cursiv::test::detail::failed(__FILE__, __LINE__, #__VA_ARGS__); \
      return;                                                           \
    }                                                                   \
  } while (0)

namespace cursiv::test {

// The failed checks of the whole program.
inline int failures = 0;

namespace detail {
inline void failed(const char* file, int line, const char* condition) {
  std::printf("FAIL %s:%d: %s\n", file, line, condition);
  std::fflush(stdout);
  ++failures;
}
}  // namespace detail

// The verdict, and the exit code: `main` ends with `return
// cursiv::test::report(...)` so the line a runner greps for is the same in
// every suite.
inline int report(const char* suite) {
  if (failures != 0) {
    std::printf("%s: %d failure(s)\n", suite, failures);
    return 1;
  }
  std::printf("%s: all checks passed\n", suite);
  return 0;
}

// The test module's verdicts, counted like a check. `cursiv::test` throws on
// a mismatch unless a hook says otherwise, and a lane that counts must reach
// its end: installed first thing in `main`, this one reports and keeps going.
void countExpectations();

// A whole file, or the empty string when it cannot be read -- what a missing
// corpus must look like to the check that reads it.
std::string readFile(const std::string& path);

}  // namespace cursiv::test
