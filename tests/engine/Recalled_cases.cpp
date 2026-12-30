#include <cstddef>
#include <source_location>
#include <string>
#include <string_view>

#include "ConformanceTest.hpp"

namespace recalled_cases {
namespace {

using namespace conformance_test;
namespace ast = tconformance::ast;

const Entry recalled{"recalled:"};

// `text` reads as statements that each keep the reading `want` tells: `e` the
// early one, `l` the late one.
void reads(std::string_view text, std::string_view want,
           std::source_location at = std::source_location::current()) {
  tree<ast::Wons>(
      recalled, text,
      [&](const ast::Wons& n) {
        std::string got;
        for (const ast::Won* item : n.all)
          got += item->name.empty() ? 'e' : 'l';
        return got == want;
      },
      at);
}

std::string times(std::size_t count, std::string_view text) {
  std::string out;
  while (count-- != 0) out += text;
  return out;
}

}  // namespace

// A choice made again keeps its reading only where the stack, the tokens and
// the gaps are those of the first one.
void run() {
  reads(times(5, "(a b)"), times(5, "e"));
  reads(times(5, "[a b)"), times(5, "l"));
  reads(times(5, "(a b)[a b)"), times(5, "el"));
  reads(times(5, "<a b)<a b )"), times(5, "el"));
  reads(times(4, "<a b) (a b ) [a b) <a b )"), times(4, "eell"));
  reads(times(4, "(a) (a b) (a, b) (a b,)"), times(16, "e"));
  reads(times(5, "(a b)(a b)[a b)[a b)"), times(5, "eell"));
  reads(times(5, "#a b )#a b\n)"), times(5, "el"));
  reads(times(5, "(a b)<a b)<a b )<a b )"), times(5, "eell"));
  reads(times(5, "{x y a){x y a!)"), times(5, "el"));

  // A tag no `!` ends is the remark the list passes, each time it is met.
  for (const std::size_t tagged : {0u, 1u, 2u, 3u, 5u})
    tree<ast::Wons>(
        {"passedremark:"}, times(tagged, "x #a b ! ") + "x ##a b c d e f ;",
        [&](const ast::Wons& n) {
          return n.all.size() == tagged + 6 && n.all[tagged]->token.empty();
        });
  // The first arm written passes it too.
  for (const std::size_t tagged : {0u, 1u, 2u, 3u, 5u})
    tree<ast::Wons>({"passedremark:"}, times(tagged, "x #a ? ") + "x ##a ? ;",
                    [&](const ast::Wons& n) {
                      return n.all.size() == tagged + 1 &&
                             n.all[tagged]->token.empty();
                    });

  // More different lists than the memory of choices holds.
  std::string text;
  constexpr unsigned kLists = 1u << 13, kItems = 13;
  for (unsigned i = 0; i < kLists; ++i) {
    text += i % 2 == 0 ? "(a" : "[a";
    for (unsigned bit = 0; bit < kItems; ++bit)
      text += (i >> bit & 1) != 0 ? " b" : ",";
    text += ')';
  }
  reads(times(3, text), times(3 * kLists / 2, "el"));
}

}  // namespace recalled_cases
