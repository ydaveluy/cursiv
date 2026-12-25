// Grammars whose predicates read tokens, and operands whose value passes
// through choices and scopes.
#pragma once

#include <cstdint>
#include <string_view>

#include "cursiv/grammar/GrammarSpec.hpp"
#include "cursiv/syntax-tree/AstNode.hpp"

namespace tpredicate {

namespace ast {
struct Item : cursiv::Extends<cursiv::AstNode> {
  string_view text;
};
struct Marked : cursiv::Extends<Item> {};
struct Sum : cursiv::Extends<Item> {
  Item* left = nullptr;
  string_view op;
  Item* right = nullptr;
};
struct Items : cursiv::Extends<cursiv::AstNode> {
  vector<Item*> items;
};
struct Values : cursiv::Extends<cursiv::AstNode> {
  int64 number = -1;
  vector<int64> numbers;
  Item* node = nullptr;
  vector<Item*> nodes;
};
}  // namespace ast

// The last word is the one whose token is followed by the end of the text.
struct Last : cursiv::GrammarSpec {
  struct WS : terminal<some(cr<" ">)> {};
  struct ID : terminal<some(cr<"a-z">)> {};
  // It shares its alphabet with the small guards over ID below, and may cross
  // their horizon.
  struct LONG : terminal<cr<"a-z"> + many(cr<"a-z >">) + lit<"!">> {};
  struct Mid : rule<create<ast::Item>(!(ref<ID> + eof) +
                                      assign<&ast::Item::text>(ref<ID>))> {};
  struct Fin : rule<create<ast::Marked>(&(ref<ID> + eof) +
                                        assign<&ast::Item::text>(ref<ID>))> {};
  struct Root
      : rule<create<ast::Items>((&(ref<LONG> + eof) + ref<LONG>) |
                                (many(append<&ast::Items::items>(ref<Mid>)) +
                                 append<&ast::Items::items>(ref<Fin>)))> {};
  using entry = Root;
  using ignored = WS;
};

// A word is marked where a `>` follows it.
struct Reach : Last {
  struct Mark : rule<create<ast::Marked>(
                    &(ref<ID> + lit<">">)+assign<&ast::Item::text>(ref<ID>))> {
  };
  struct Plain : rule<create<ast::Item>(assign<&ast::Item::text>(ref<ID>))> {};
  struct Root : rule<create<ast::Items>(
                    many(append<&ast::Items::items>(ref<Mark> | ref<Plain>)) +
                    option(lit<">">))> {};
};

// The same predicate, read through a data rule.
struct ReachRule : Reach {
  struct Ahead : rule<ref<ID> + lit<">">> {};
  struct Mark : rule<create<ast::Marked>(&ref<Ahead> +
                                         assign<&ast::Item::text>(ref<ID>))> {};
  struct Root : rule<create<ast::Items>(
                    many(append<&ast::Items::items>(ref<Mark> | ref<Plain>)) +
                    option(lit<">">))> {};
};

// Whether a word is marked depends on all the words behind it.
struct Awaited : Reach {
  struct Mark
      : rule<create<ast::Marked>(
            &(some(ref<ID>) + lit<">">)+assign<&ast::Item::text>(ref<ID>))> {};
  struct Root : rule<create<ast::Items>(
                    some(append<&ast::Items::items>(ref<Mark> | ref<Plain>)) +
                    (lit<">"> | lit<"<">))> {};
};

// The state past `b a` acts on `>` only for its condition.
struct CloseOr : Last {
  struct Root : rule<create<ast::Items>(lit<"b"> + lit<"a"> +
                                        (&lit<">"> | lit<"c"> | lit<"b">))> {};
};

// A name before a `:` is marked, `then` too. The repetition the condition
// begins with also follows an operand.
struct Labels : Last {
  static constexpr auto gap = many(lit<";">);
  struct Name : rule<create<ast::Item>(assign<&ast::Item::text>(ref<ID>))> {};
  struct Sum : infix<Name, ast::Sum, levels(left(lit<"+">))> {};
  struct Label : rule<create<ast::Marked>(assign<&ast::Item::text>(ref<ID>) +
                                          lit<":">)> {};
  struct Then
      : rule<create<ast::Item>(
            !(gap + ref<ID> + lit<":">)+assign<&ast::Item::text>(kw<"then">))> {
  };
  struct Group
      : rule<create<ast::Sum>(lit<"("> + assign<&ast::Sum::left>(ref<Sum>) +
                              gap + lit<")">)> {};
  struct Root : rule<create<ast::Items>(
                    many(append<&ast::Items::items>(ref<Label> | ref<Then> |
                                                    ref<Group> | ref<Sum>) +
                         gap))> {};
};

// A keyword its gap may refuse where a trivia ties with it: the trivia is
// crossed. An item behind `=` ends on `;`.
struct Hushed : cursiv::GrammarSpec {
  static constexpr auto word_boundary = w | cr<"-">;
  struct WS : terminal<some(cr<" ">)> {};
  struct ID : terminal<some(cr<"a-z">)> {};
  struct MUTE : terminal<cr<"N"> | lit<"if!"> | lit<"if-"> | lit<"GO!"> |
                         lit<"%!"> | lit<":!">> {};
  struct Keyword
      : rule<create<ast::Marked>(assign<&ast::Item::text>(kw<"if"> | ikw<"go"> |
                                                          kw<"%"> | lit<":">) +
                                 lit<"!">)> {};
  struct Item : rule<create<ast::Item>(assign<&ast::Item::text>(ref<ID>) +
                                       option(gap::none + kw<"N">))> {};
  struct Ended
      : rule<create<ast::Marked>(lit<"="> + assign<&ast::Item::text>(ref<ID>) +
                                 option(gap::none + kw<"N">) + lit<";">)> {};
  struct Root : rule<create<ast::Items>(many(append<&ast::Items::items>(
                    ref<Item> | ref<Ended> | ref<Keyword>)))> {};
};

// A dash that a blank follows, told once the blank is read, ends where the
// plain dash does.
struct Dashed : Reach {
  static constexpr auto spaced = lit<"-", &lit<" ">>;
  static constexpr auto word = append<&ast::Items::items>(ref<Plain>);
  struct Root : rule<create<ast::Items>(word + !spaced + lit<"-"> + word)> {};
};
struct DashedOnly : Dashed {
  struct Root : rule<create<ast::Items>(word + &spaced + lit<"-"> + word)> {};
};

// A condition on a terminal that looks ahead before it chooses.
struct Headed : Reach {
  struct RULE : terminal<some(lit<"=">)> {};
  struct HEAD
      : terminal<&(some(cr<"a-z">) + lit<"=">)+(some(cr<"a-z">) | lit<"_">)> {};
  struct Head
      : rule<create<ast::Marked>(
            &ref<HEAD> + assign<&ast::Item::text>(ref<ID>) + ref<RULE>)> {};
  struct Root
      : rule<create<ast::Items>(
            append<&ast::Items::items>(ref<Head>) |
            (append<&ast::Items::items>(ref<Plain>) + option(ref<RULE>)))> {};
};

// Operands pass their value through choices and scopes.
struct Values : Last {
  struct INTEGER : terminal<as<std::int64_t>(some(d))> {};
  struct Name : rule<create<ast::Item>(assign<&ast::Item::text>(ref<ID>))> {};
  struct Bang : rule<create<ast::Item>(lit<"!">)> {};
  static constexpr auto number = ref<INTEGER>;
  static constexpr auto node = ref<Name> | ref<Bang>;
  static constexpr auto seven = as<std::int64_t{7}>(lit<"!">);
  struct Tight : rule<assign<&ast::Values::number>(tight(number))> {};
  struct Scoped
      : rule<assign<&ast::Values::number>(skip(ignore<WS>, hide<>, number))> {};
  struct Chosen : rule<assign<&ast::Values::number>(number | seven)> {};
  struct Nested : rule<assign<&ast::Values::number>(
                      tight(skip(ignore<WS>, hide<>, number | seven)))> {};
  struct Appended
      : rule<many(append<&ast::Values::numbers>(tight(number) | seven))> {};
  struct Node : rule<assign<&ast::Values::node>(tight(node))> {};
  struct Nodes : rule<many(append<&ast::Values::nodes>(
                     skip(ignore<WS>, hide<>, node)))> {};
  struct Root
      : rule<(lit<"tight:"> + ref<Tight>) | (lit<"scope:"> + ref<Scoped>) |
             (lit<"choice:"> + ref<Chosen>) | (lit<"nested:"> + ref<Nested>) |
             (lit<"append:"> + ref<Appended>) | (lit<"node:"> + ref<Node>) |
             (lit<"nodes:"> + ref<Nodes>)> {};
};

struct Suite : Last {
  static constexpr auto word_boundary = Hushed::word_boundary;
  struct Root
      : rule<ref<Last::Root> | (lit<"reach:"> + ref<Reach::Root>) |
             (lit<"reachrule:"> + ref<ReachRule::Root>) |
             (lit<"awaited:"> + ref<Awaited::Root>) |
             (lit<"closeor:"> + ref<CloseOr::Root> + lit<">">) |
             (lit<"hushed:"> + skip(ignore<Hushed::WS>, hide<Hushed::MUTE>,
                                    ref<Hushed::Root> + eof)) |
             (lit<"dashed:"> + ref<Dashed::Root>) |
             (lit<"dashedonly:"> + ref<DashedOnly::Root>) |
             (lit<"headed:"> + ref<Headed::Root>) |
             (lit<"labels:"> + ref<Labels::Root>) |
             (lit<"values:"> + ref<Values::Root>)> {};
  using entry = Root;
};

}  // namespace tpredicate
