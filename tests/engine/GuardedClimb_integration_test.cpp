#include <string_view>

#include "cursiv/Check.hpp"
#include "cursiv/parser/Parser.hpp"
#include "engine/GuardedClimbAst.hpp"
#include "guardedclimblr/generated/Base/Module.hpp"
int main() {
  const auto parser = tguardedclimb::generated::Base::createParser();
  for (std::string_view text :
       {"f(g(0))", "x op", "x op y", "x match {case y => y}",
        "x match {case s\"$a${b}\" => a}", "for (x <- ys) yield x",
        "for (x ← ys) yield x"}) {
    const auto r = parser->parse(text, cursiv::kNoCancel);
    bool ok =
        r.accepted && !r.cst().recovered() && r.diagnostics.empty() && r.value;
    if (text == "x op") {
      auto* p = cursiv::ast_cast<tguardedclimb::Postfix>(r.value);
      auto* operand =
          p ? cursiv::ast_cast<tguardedclimb::Ident>(p->operand) : nullptr;
      ok &= p && p->name == "op" && operand && operand->name == "x";
    }
    if (text == "x op y") {
      auto* p = cursiv::ast_cast<tguardedclimb::Binary>(r.value);
      auto* left =
          p ? cursiv::ast_cast<tguardedclimb::Ident>(p->left) : nullptr;
      auto* right =
          p ? cursiv::ast_cast<tguardedclimb::Ident>(p->right) : nullptr;
      ok &= p && p->op == "op" && left && left->name == "x" && right &&
            right->name == "y";
    }
    if (text.starts_with("f(")) {
      auto* p = cursiv::ast_cast<tguardedclimb::Call>(r.value);
      ok &= p && p->args.size() == 1 &&
            cursiv::ast_cast<tguardedclimb::Call>(p->args[0]);
    }
    if (text.starts_with("x match")) {
      auto* p = cursiv::ast_cast<tguardedclimb::Match>(r.value);
      auto* operand =
          p ? cursiv::ast_cast<tguardedclimb::Ident>(p->operand) : nullptr;
      auto* body =
          p ? cursiv::ast_cast<tguardedclimb::Ident>(p->body) : nullptr;
      ok &= p && operand && operand->name == "x" && body && p->pattern &&
            p->operand->parent == p && p->pattern->parent == p &&
            p->body->parent == p;
      if (text == "x match {case y => y}") {
        auto* pattern =
            p ? cursiv::ast_cast<tguardedclimb::Bind>(p->pattern) : nullptr;
        ok &= pattern && pattern->name == "y" && body && body->name == "y";
      }
      if (text.find("s\"") != text.npos)
        ok &= p && cursiv::ast_cast<tguardedclimb::Pattern>(p->pattern) &&
              cursiv::ast_cast<tguardedclimb::Pattern>(p->pattern)
                      ->parts.size() == 2;
    }
    if (text.starts_with("for")) {
      auto* p = cursiv::ast_cast<tguardedclimb::For>(r.value);
      ok &= p && p->generators.size() == 1 && p->generators[0]->source &&
            p->body && p->generators[0]->pattern;
    }
    CHECK(ok);
  }
  // A root nest may also own the text skipped after its suffix.
  for (std::string_view text : {"f(0) }", "} f(0)", "f(0 })"}) {
    const auto r = parser->parse(text, cursiv::kNoCancel);
    CHECK(r.accepted && r.cst().recovered());
    auto* call = cursiv::ast_cast<tguardedclimb::Call>(r.value);
    CHECK(call && call->args.size() == 1);
  }
  const auto r = parser->parse("f(0)(1) }", cursiv::kNoCancel);
  CHECK(r.accepted && r.cst().recovered());
  auto* outer = cursiv::ast_cast<tguardedclimb::Call>(r.value);
  auto* inner =
      outer ? cursiv::ast_cast<tguardedclimb::Call>(outer->callee) : nullptr;
  CHECK(inner && inner->parent == outer);
  if (inner) {
    for (auto* call : {inner, outer}) {
      auto* arg = call->args.size() == 1
                      ? cursiv::ast_cast<tguardedclimb::Number>(call->args[0])
                      : nullptr;
      CHECK(arg && arg->parent == call &&
            arg->text == (call == inner ? "0" : "1"));
    }
  }
  // A symbol of the class the arrow's guard refuses, two or three bytes long,
  // leaves no arrow.
  for (std::string_view text :
       {"for (x <-\u2218 ys) yield x", "for (x <-\u00a9 ys) yield x"})
    CHECK(!parser->parse(text, cursiv::kNoCancel).diagnostics.empty());
  // A blank line behind a word operator ends the expression; one break does
  // not.
  CHECK(parser->parse("x op\ny", cursiv::kNoCancel).diagnostics.empty());
  CHECK(!parser->parse("x op\n\ny", cursiv::kNoCancel).diagnostics.empty());
  return cursiv::test::report("GuardedClimb_integration_test");
}
