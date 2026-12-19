#pragma once

// Boolean words convert by branch or by whole token. A size token reads a
// nested choice of keywords in either case.

#include "cursiv/grammar/GrammarSpec.hpp"
#include "cursiv/syntax-tree/AstNode.hpp"

namespace twords {

namespace ast {
struct Item : cursiv::Extends<cursiv::AstNode> {
  string_view name;
  boolean flag = false;
  string_view size;
  reference<Item> target;
};
// Its own text `target` hides the inherited reference.
struct Named : cursiv::Extends<Item> {
  string_view target;
};
struct Items : cursiv::Extends<cursiv::AstNode> {
  vector<Item*> items;
};
}  // namespace ast

struct Suite : cursiv::GrammarSpec {
  struct WS : terminal<some(s)> {};
  struct COMMENT : terminal<lit<"//"> + many(cr<R"(^\r\n)">)> {};
  struct ID : terminal<cr<"a-zA-Z_"> + many(w)> {};
  struct DocumentedBool
      : rule<as<true>(ikw<"TRUE">.doc<"Enables the feature.">()) |
             as<false>(ikw<"FALSE">)> {};
  struct WHOLE : terminal<as<bool>(ikw<"TRUE"> | ikw<"FALSE">)> {};
  struct Bool : rule<as<true>(ikw<"TRUE">) | as<false>(ikw<"FALSE">)> {};
  struct SIZE : terminal<(kw<"s"> | kw<"small">) | (ikw<"L"> | ikw<"large">)> {
  };
  struct STATUS : terminal<ikw<"active">> {};

  struct BranchItem
      : rule<create<ast::Item>(assign<&ast::Item::name>(ref<ID>) +
                               assign<&ast::Item::flag>(ref<DocumentedBool>) +
                               lit<";">)> {};
  struct WholeItem : rule<create<ast::Item>(
                         assign<&ast::Item::name>(ref<ID>) +
                         assign<&ast::Item::flag>(ref<WHOLE>) + lit<";">)> {};
  struct RuleItem : rule<create<ast::Item>(assign<&ast::Item::name>(ref<ID>) +
                                           assign<&ast::Item::flag>(ref<Bool>) +
                                           lit<";">)> {};
  struct SizeItem : rule<create<ast::Item>(assign<&ast::Item::name>(ref<ID>) +
                                           assign<&ast::Item::size>(ref<SIZE>) +
                                           lit<";">)> {};
  struct MaskedSizeItem : rule<create<ast::Item>(
                              (assign<&ast::Item::size>(ref<SIZE>) + lit<":">) |
                              lit<"s:"> | lit<"L:"> | lit<"l:">)> {};
  // A name in several tokens, through rules that write nothing on the way.
  struct Part : rule<ref<ID> | kw<"in">> {};
  struct Path : rule<some(ref<Part>, lit<".">)> {};
  struct PathItem : rule<create<ast::Item>(
                        assign<&ast::Item::name>(ref<Path>) + lit<"->"> +
                        assign<&ast::Item::target>(ref<Path>) + lit<";">)> {};
  // A keyword beside a reference, after it in the grammar.
  struct CapItem
      : rule<create<ast::Item>(
            assign<&ast::Item::name>(ref<ID>) + lit<":"> +
            (assign<&ast::Item::target>(ref<ID>) | kw<"none">)+lit<";">)> {};
  // A reference first in its rule: the caret enters the rule to write it.
  struct NewItem : rule<create<ast::Item>(assign<&ast::Item::target>(ref<ID>) +
                                          lit<";">)> {};
  // A dot and eight letters or more as one token, which only a condition reads.
  struct DOTTED : terminal<lit<"."> + repeat<8, 8>(cr<"a-zA-Z">) + many(w)> {};
  // A run of `y`, and a count of them that the run reads on into.
  struct RUN : terminal<some(lit<"y">)> {};
  struct AT : terminal<cr<"@">> {};
  struct COUNT : terminal<repeat<1, 32>(repeat<1, 32>(lit<"y">))> {};
  // A dash, a tilde and eight letters or more as one token, which only a
  // condition that begins a token earlier reads.
  struct DASHED
      : terminal<lit<"-~"> + repeat<8, 8>(cr<"a-v">) + many(cr<"a-v">)> {};
  // The same with digits, which no keyword spells.
  struct NUMBERED
      : terminal<lit<"-~"> + repeat<8, 8>(cr<"0-9">) + many(cr<"0-9">)> {};
  struct DIGITS : terminal<some(cr<"0-9">)> {};
  // A letter of a to f, a dash as a token of its own, and either with the
  // text up to a semicolon, read only after `runon:`.
  struct LETTER : terminal<cr<"a-f">> {};
  struct DASH : terminal<lit<"-">> {};
  struct RUNON : terminal<(cr<"a-f"> | lit<"-">)+many(cr<"^;">)> {};
  // Counts of `w` read only at the end of the text, a long one and a short one.
  struct LAST : terminal<repeat<1, 32>(repeat<1, 32>(lit<"w">)) + eof> {};
  struct FEW : terminal<repeat<1, 8>(repeat<1, 8>(lit<"w">)) + eof> {};
  struct LAST_MIXED : terminal<repeat<1, 32>(repeat<1, 32>(cr<"wx">)) + eof> {};
  struct FEW_MIXED : terminal<repeat<1, 8>(repeat<1, 8>(cr<"wx">)) + eof> {};
  struct END_GUARD : terminal<some(lit<"w">) + &(lit<";"> + eof)> {};
  struct END_PAIRS : terminal<some(lit<"wx">) + &(lit<";;"> + eof)> {};
  struct END_UTF8 : terminal<some(lit<"é">) + &(lit<"→"> + eof)> {};
  struct END_OTHER : terminal<some(lit<"wx">) + &(lit<";;"> + eof)> {};
  struct LONG : terminal<some(lit<"a">) + lit<"b">> {};
  // A group whose body reads two ways until it closes, in a list that reads
  // two ways to its end.
  struct Nested;
  struct NestedItem : rule<ref<Nested> | lit<"a">> {};
  struct NestedTwinItem : rule<ref<Nested> | lit<"a">> {};
  struct NestedBody : rule<many(ref<NestedItem>)> {};
  struct NestedTwin : rule<many(ref<NestedTwinItem>)> {};
  struct Nested
      : rule<lit<"("> + (ref<NestedBody> | ref<NestedTwin>)+lit<")">> {};
  struct Root
      : rule<create<ast::Items>(
            (lit<"path:"> + many(append<&ast::Items::items>(ref<PathItem>))) |
            (lit<"cap:"> + many(append<&ast::Items::items>(ref<CapItem>))) |
            (lit<"new:"> + many(append<&ast::Items::items>(ref<NewItem>))) |
            // A condition reads the name with the dot before it.
            (lit<"dotted:"> +
             append<&ast::Items::items>(create<ast::Item>(
                 (&(lit<"-"> + ref<DOTTED>)+lit<"-"> + lit<"."> +
                  assign<&ast::Item::name>(ref<ID>)) |
                 (lit<"-"> + lit<"."> + lit<";">)))) |
            (lit<"chain:"> + ref<RUN> + option(ref<COUNT>)) |
            (lit<"crossed:"> +
             append<&ast::Items::items>(create<ast::Item>(
                 (&(lit<"x"> + ref<DASHED>)+lit<"x"> + lit<"-"> + lit<"~"> +
                  assign<&ast::Item::name>(ref<ID>)) |
                 (lit<"x"> + lit<"-"> + lit<"~"> + lit<";">)))) |
            (lit<"crossnum:"> +
             append<&ast::Items::items>(create<ast::Item>(
                 (&(lit<"x"> + ref<NUMBERED>)+lit<"x"> + lit<"-"> + lit<"~"> +
                  assign<&ast::Item::name>(ref<DIGITS>)) |
                 (lit<"x"> + lit<"-"> + lit<"~"> + lit<";">)))) |
            // A range of two letters or dashes, or three items of one.
            (lit<"ranges:"> +
             many(append<&ast::Items::items>(create<ast::Item>(
                 assign<&ast::Item::name>(ref<LETTER> | ref<DASH>) +
                 option(lit<"-"> +
                        assign<&ast::Item::size>(ref<LETTER> | ref<DASH>)))))) |
            (lit<"runon:"> +
             append<&ast::Items::items>(create<ast::Item>(
                 assign<&ast::Item::name>(ref<RUNON>) + lit<";">))) |
            (lit<"nested:"> + (ref<NestedBody> | ref<NestedTwin>)) |
            (lit<"last:"> + (ref<LAST> | lit<";">)) |
            (lit<"few:"> + (ref<FEW> | lit<";">)) |
            (lit<"mixedlast:"> + (ref<LAST_MIXED> | lit<";">)) |
            (lit<"mixedfew:"> + (ref<FEW_MIXED> | lit<";">)) |
            (lit<"guardend:"> + append<&ast::Items::items>(create<ast::Item>(
                                    (assign<&ast::Item::name>(ref<END_GUARD>) |
                                     lit<"#">)+lit<";">))) |
            (lit<"guardpairs:"> + append<&ast::Items::items>(create<ast::Item>((
                                      assign<&ast::Item::name>(ref<END_PAIRS>) |
                                      lit<"#">)+lit<";;">))) |
            (lit<"crossing:"> + append<&ast::Items::items>(create<ast::Item>(
                                    many(ref<LONG> | lit<"a">) +
                                    assign<&ast::Item::name>(lit<"x">)))) |
            (lit<"guardutf8:"> + append<&ast::Items::items>(create<ast::Item>(
                                     (assign<&ast::Item::name>(ref<END_UTF8>) |
                                      lit<"#">)+lit<"→">))) |
            (lit<"guardelect:"> +
             append<&ast::Items::items>(create<ast::Item>(
                 (gap::none + assign<&ast::Item::name>(ref<END_PAIRS>) +
                  lit<";;">) |
                 (gap::line + assign<&ast::Item::size>(ref<END_OTHER>) +
                  lit<";;">) |
                 (lit<"#"> + lit<";;">)))) |
            // A literal `a` read only before `;c`, beside a name.
            (lit<"guard:"> +
             ((ref<ID> + lit<";"> + option(lit<"c"> | lit<"e">)) |
              (lit<"a", &lit<";c">> + lit<";"> + lit<"d">))) |
            (lit<"guard2:"> +
             ((ref<ID> + lit<";"> + lit<":"> + option(lit<"e">)) |
              (lit<"a", &lit<";:c">> + lit<";"> + lit<":"> + lit<"c"> +
               lit<"!">))) |
            (lit<"middle:"> +
             append<&ast::Items::items>(create<ast::Item>(
                 lit<"!@~#"> |
                 (lit<"!"> + ((lit<"@", &lit<"~qqq">> + lit<"~"> +
                               assign<&ast::Item::name>(ref<ID>)) |
                              (ref<AT> + lit<"~"> + lit<";">)))))) |
            (lit<"hide:"> + append<&ast::Items::items>(create<ast::Named>(
                                assign<&ast::Item::target>(ref<ID>) + lit<":"> +
                                assign<&ast::Named::target>(kw<"done">)))) |
            // A space followed by `a` is a token there.
            (lit<"spaced:"> +
             ((lit<" ", &lit<"a">> + lit<"b">) | (lit<"a"> + lit<";">))) |
            (lit<"masked:"> + append<&ast::Items::items>(ref<MaskedSizeItem>)) |
            (lit<"case:"> +
             append<&ast::Items::items>(create<ast::Item>(
                 (assign<&ast::Item::name>(ref<STATUS>) + lit<":">) |
                 lit<"active:">))) |
            (lit<"branch:"> +
             many(append<&ast::Items::items>(ref<BranchItem>))) |
            (lit<"whole:"> + many(append<&ast::Items::items>(ref<WholeItem>))) |
            (lit<"rule:"> + many(append<&ast::Items::items>(ref<RuleItem>))) |
            (lit<"size:"> + many(append<&ast::Items::items>(ref<SizeItem>))))> {
  };
  using entry = Root;
  using ignored = WS;
  using hidden = COMMENT;
};

struct Cyclic : cursiv::GrammarSpec {
  struct WORD : terminal<many(lit<"wx">) + lit<"y"> + eof> {};
  struct Root : rule<create<ast::Item>(assign<&ast::Item::name>(ref<WORD>))> {};
  using entry = Root;
};

}  // namespace twords
