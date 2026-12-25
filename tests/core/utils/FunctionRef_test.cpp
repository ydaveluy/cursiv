// A `FunctionRef` calls what it was bound to: a function, a pointer read at
// binding, a borrowed callable whose later state it sees.

#include "cursiv/utils/FunctionRef.hpp"

#include <string>
#include <type_traits>
#include <utility>

#include "cursiv/Check.hpp"

namespace {
int next(int n) { return n + 1; }
int previous(int n) noexcept { return n - 1; }
auto from_temporary_pointer() { return cursiv::FunctionRef<int(int)>(&next); }
struct Value {
  int offset = 4;
  int operator()(int n) const { return n + offset; }
};
struct Base {};
struct Derived : Base {};

// A reference result binds to a reference the callable returns, never to a
// temporary made from what it returns.
void a_reference_result_is_never_a_temporary() {
  using Reads = cursiv::FunctionRef<const std::string&()>;
  const auto byValue = [] { return std::string("made"); };
  static_assert(!std::is_constructible_v<Reads, decltype(byValue)&>);
  static_assert(!std::is_constructible_v<Reads, std::string (*)()>);
  static_assert(!std::is_constructible_v<cursiv::FunctionRef<std::string && ()>,
                                         decltype(byValue)&>);
  int number = 1;
  const auto widened = [&number]() -> int& { return number; };
  static_assert(!std::is_constructible_v<cursiv::FunctionRef<const long&()>,
                                         decltype(widened)&>);
  std::string text = "kept";
  const auto byReference = [&text]() -> std::string& { return text; };
  const auto byMove = [&text]() -> std::string&& { return std::move(text); };
  static_assert(std::is_constructible_v<Reads, std::string& (*)()>);
  const Reads kept(byReference);
  CHECK(&kept() == &text);
  const Reads moved(byMove);
  CHECK(&moved() == &text);
  Derived derived;
  const auto asDerived = [&derived]() -> Derived& { return derived; };
  const cursiv::FunctionRef<const Base&()> base(asDerived);
  CHECK(&base() == &derived);
  // A value or no result converts or drops what the callable returns.
  CHECK(cursiv::FunctionRef<std::string()>(byReference)() == "kept");
  CHECK(cursiv::FunctionRef<long()>(widened)() == 1);
  const cursiv::FunctionRef<void()> dropped(byValue);
  dropped();
}
}  // namespace

int main() {
  a_reference_result_is_never_a_temporary();
  cursiv::FunctionRef<int(int)> direct(next);
  CHECK(direct(7) == 8);
  auto held = from_temporary_pointer();
  CHECK(held(2) == 3);
  auto pointer = &next;
  cursiv::FunctionRef<int(int)> copied(pointer);
  pointer = &previous;
  CHECK(copied(2) == 3);
  CHECK(cursiv::FunctionRef<int(int)>(&previous)(2) == 1);
  Value value;
  cursiv::FunctionRef<int(int)> borrowed(value);
  CHECK(borrowed(1) == 5);
  value.offset = 8;
  CHECK(borrowed(1) == 9);
  const Value constant{3};
  cursiv::FunctionRef<int(int)> constBorrowed(constant);
  CHECK(constBorrowed(2) == 5);
  auto mutableCallback = [count = 0]() mutable { return ++count; };
  cursiv::FunctionRef<int()> mutableBorrowed(mutableCallback);
  CHECK(mutableBorrowed() == 1);
  CHECK(mutableBorrowed() == 2);
  CHECK(mutableCallback() == 3);
  static_assert(!std::is_constructible_v<cursiv::FunctionRef<int()>,
                                         const decltype(mutableCallback)&>);
  int calls = 0;
  const auto callback = [&] { return ++calls; };
  cursiv::FunctionRef<void()> discard(callback);
  discard();
  CHECK(calls == 1);
  cursiv::FunctionRef<void(int)> discarded_function(next);
  discarded_function(3);
  static_assert(std::is_trivially_copyable_v<decltype(borrowed)>);
  return cursiv::test::report("FunctionRef_test");
}
