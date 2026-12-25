#pragma once

// Small languages the lanes read through the parser, each behind its own
// opening keyword in one grammar: no rule is shared, so each case reads as its
// grammar alone does.

#include <cstdint>

#include "cursiv/grammar/GrammarSpec.hpp"
#include "cursiv/syntax-tree/AstNode.hpp"
#include "grammars/MenuGrammar.hpp"
#include "grammars/PassesGrammar.hpp"
#include "grammars/TagGrammar.hpp"

namespace tsmall {
struct Words : cursiv::GrammarSpec {
  struct WS : terminal<some(s)> {};
  struct ID : terminal<some(cr<"a-z">)> {};
  struct NAME : terminal<cr<"a-zA-Z_"> + many(w)> {};
  struct INT : terminal<as<std::int64_t>(some(d))> {};
};
}  // namespace tsmall

// Postfix nests under an infix: a repair that gives up on part of a postfix
// chain leaves its finished nests inside the recovered region, with no rule
// of theirs left to wrap.
namespace tnestrec {

namespace ast {
struct Expr : cursiv::Extends<cursiv::AstNode> {};
struct Name : cursiv::Extends<Expr> {
  string_view name;
};
struct Num : cursiv::Extends<Expr> {
  int64 value = 0;
};
struct Bin : cursiv::Extends<Expr> {
  Expr* left = nullptr;
  string_view op;
  Expr* right = nullptr;
};
struct Call : cursiv::Extends<Expr> {
  Expr* callee = nullptr;
  vector<Expr*> args;
};
struct Member : cursiv::Extends<Expr> {
  Expr* receiver = nullptr;
  string_view member;
};
struct Stmt : cursiv::Extends<cursiv::AstNode> {
  Expr* expr = nullptr;
};
struct Model : cursiv::Extends<cursiv::AstNode> {
  vector<Stmt*> stmts;
};
}  // namespace ast

struct G : tsmall::Words {
  struct Expr;
  struct NameR : rule<assign<&ast::Name::name>(ref<ID>)> {};
  struct NumR : rule<assign<&ast::Num::value>(ref<INT>)> {};
  struct Paren : rule<lit<"("> + ref<Expr> + lit<")">> {};
  struct Postfix
      : rule<(ref<NameR> | ref<NumR> | ref<Paren>)+many(
            nest<ast::Call, &ast::Call::callee>(
                lit<"("> + many(append<&ast::Call::args>(ref<Expr>), lit<",">) +
                lit<")">) |
            nest<ast::Member, &ast::Member::receiver>(
                lit<"."> + assign<&ast::Member::member>(ref<ID>)))> {};
  struct Sum
      : infix<Postfix, ast::Bin, levels(left(lit<"*">), left(lit<"+">))> {};
  struct Expr : rule<ref<Sum>> {};
  struct StmtR : rule<assign<&ast::Stmt::expr>(ref<Expr>) + lit<";">> {};
  struct Model
      : rule<create<ast::Model>(many(append<&ast::Model::stmts>(ref<StmtR>)))> {
  };
};

}  // namespace tnestrec

// A character class holding SOME bytes past 0x7F and not all: the eight-byte
// step reads a lane's low seven bits, so what it makes of the high half is
// all or nothing.
namespace thigh {

namespace ast {
struct Doc : cursiv::Extends<cursiv::AstNode> {
  string_view name;
};
}  // namespace ast

struct G : tsmall::Words {
  struct HIGH : terminal<some(cr<R"(^A-Z?=)">)> {};
  // Spellings the generated source must still compile: a trigraph, and
  // bytes that start no scalar.
  struct Root : rule<create<ast::Doc>(assign<&ast::Doc::name>(ref<HIGH>) +
                                      option(lit<"?\?="> | lit<"\xff\xfe">))> {
  };
};

}  // namespace thigh

// Two precedence tables over one operand put '+' on different steps, so each
// reads a '+' of its own. Behind `sum` the stack takes the first alone; behind
// `either` the token after the operand decides.

namespace tsteps {

namespace ast {
struct Expr : cursiv::Extends<cursiv::AstNode> {};
struct Name : cursiv::Extends<Expr> {
  string_view name;
};
struct Sum : cursiv::Extends<Expr> {
  Expr* left = nullptr;
  string_view op;
  Expr* right = nullptr;
};
struct Arg : cursiv::Extends<Expr> {
  Expr* left = nullptr;
  string_view op;
  Expr* right = nullptr;
};
struct Stmt : cursiv::Extends<cursiv::AstNode> {
  Expr* value = nullptr;
};
}  // namespace ast

struct G : tsmall::Words {
  struct Primary
      : rule<create<ast::Name>(assign<&ast::Name::name>(ref<NAME>))> {};
  struct Sum
      : infix<Primary, ast::Sum, levels(left(lit<"*">), left(lit<"+">))> {};
  struct Arg : infix<Primary, ast::Arg,
                     levels(left(lit<"*">), left(lit<"+">), left(lit<"-">))> {};
  struct Root
      : rule<create<ast::Stmt>(
            (kw<"sum"> + assign<&ast::Stmt::value>(ref<Sum>) + lit<";">) |
            (kw<"either"> +
             ((assign<&ast::Stmt::value>(ref<Sum>) + lit<";">) |
              (assign<&ast::Stmt::value>(ref<Arg>) + lit<">">))))> {};
};

}  // namespace tsteps

namespace tsmall {
struct G : Words {
  struct Case : rule<(kw<"nest"> + ref<tnestrec::G::Model>) |
                     (kw<"high"> + ref<thigh::G::Root>) |
                     (kw<"steps"> + ref<tsteps::G::Root>) |
                     (lit<"menu:"> + ref<tmenu::Base::UnitRule>) |
                     (lit<"tag:"> + ref<ttag::Base::Root>) |
                     (lit<"passes:"> + ref<tpasses::G::Case>)> {};
  using entry = Case;
  using ignored = WS;
};
}  // namespace tsmall
