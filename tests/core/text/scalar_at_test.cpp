#include "cursiv/text/scalar_at.hpp"

#include <cstddef>
#include <initializer_list>
#include <string>
#include <string_view>

#include "cursiv/Check.hpp"

namespace {

// The first and the last scalar of each length in bytes.
void a_scalar_is_written_as_it_is_read() {
  for (const std::string_view bytes : {"\x7F", "\u0080", "\u07FF", "\u0800",
                                       "\uFFFF", "\U00010000", "\U0010FFFF"}) {
    std::size_t size = 0;
    std::string written;
    cursiv::appendScalar(written,
                         cursiv::scalarAt(bytes.data(), bytes.size(), size));
    CHECK(size == bytes.size());
    CHECK(written == bytes);
  }
}

// A control byte is spelled in octal, which no digit after it extends.
void a_text_is_quoted_as_messages_show_it() {
  CHECK(cursiv::quote(std::string_view("a\0b\1771\n'\\", 8)) ==
        R"('a\000b\1771\n\'\\')");
  CHECK(cursiv::quote("x`y", '`') == R"(`x\`y`)");
}

}  // namespace

int main() {
  a_scalar_is_written_as_it_is_read();
  a_text_is_quoted_as_messages_show_it();
  return cursiv::test::report("scalar_at_test");
}
