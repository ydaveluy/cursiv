#pragma once

// Statements a semicolon or a line break ends, as in ECMAScript: a refused
// token after a line break, a closing brace or the end implies the semicolon; a
// restricted production refuses a line break before what follows.

#include "cursiv/grammar/GrammarSpec.hpp"
#include "grammars/AsiAst.hpp"

namespace tasi {

struct G : cursiv::GrammarSpec {
  struct WS : terminal<some(s)> {};
  struct COMMENT : terminal<through(lit<"/*">, lit<"*/">)> {};
  struct ID : terminal<some(cr<"a-z">)> {};
  // Two readings of `/`: an operator after an operand, a regex where an
  // operand is expected -- after `return`, never after a name.
  struct REGEX : terminal<lit<"/"> + some(cr<"a-z ">) + lit<"/">> {};
  static constexpr auto eos = implied(lit<";">, gap::line | &lit<"}"> | eof);
  struct Expr;
  // A name, called any number of times: `a \n (b)` is one call. A postfix
  // `++` may not follow a line break: `a \n ++` ends the statement at `a`.
  struct Expr : rule<create<ast::Stmt>(
                    (assign<&ast::Stmt::head>(ref<ID> | ref<REGEX>) |
                     (flag<&ast::Stmt::obj>(lit<"{">) +
                      assign<&ast::Stmt::head>(ref<ID>) + lit<"}">)) +
                    many(lit<"("> +
                         many(append<&ast::Stmt::args>(ref<Expr>), lit<",">) +
                         lit<")">) +
                    many(lit<"/"> + append<&ast::Stmt::divs>(ref<Expr>)) +
                    option(!gap::line + flag<&ast::Stmt::inc>(lit<"++">)))> {};
  struct Stmt;
  struct Block
      : rule<create<ast::Stmt>(
            lit<"{"> + many(append<&ast::Stmt::body>(ref<Stmt>)) + lit<"}">)> {
  };
  // `return \n x` is a bare return, then `x`: the operand may not follow a
  // line break.
  struct Return
      : rule<create<ast::Stmt>(
            flag<&ast::Stmt::ret>(kw<"return">) +
            option(!gap::line + append<&ast::Stmt::args>(ref<Expr>)) + eos)> {};
  struct Empty : rule<create<ast::Stmt>(flag<&ast::Stmt::empty>(lit<";">))> {};
  struct ExprStmt : rule<!lit<"{"> + ref<Expr> + eos> {};
  // `go` is a keyword and a name both, as `yield` is: `go c` hands over,
  // `go \n c` is a bare `go` then `c`, and `go(c)` a call of the name.
  struct Go
      : rule<create<ast::Stmt>(
            flag<&ast::Stmt::go>(kw<"go">) +
            option(!gap::line + append<&ast::Stmt::args>(ref<Expr>)) + eos)> {};
  struct Stmt
      : rule<ref<ExprStmt> | ref<Block> | ref<Return> | ref<Go> | ref<Empty>> {
  };
  struct Doc
      : rule<create<ast::Doc>(many(append<&ast::Doc::body>(ref<Stmt>)))> {};
  using entry = Doc;
  using ignored = list<WS, COMMENT>;
};

}  // namespace tasi
