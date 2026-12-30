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
  struct Kind : rule<kw<"int"> + option(lit<"["> + lit<"]">)> {};
  struct Word : rule<ikw<"TRUE"> | ikw<"FALSE">> {};
  // A keyword beside a reference, after it in the grammar.
  struct CapItem
      : rule<create<ast::Item>(
            assign<&ast::Item::name>(ref<ID>) + lit<":"> +
            (assign<&ast::Item::target>(ref<ID>) | kw<"none">)+lit<";">)> {};
  // A reference first in its rule: the caret enters the rule to write it.
  struct NewItem : rule<create<ast::Item>(assign<&ast::Item::target>(ref<ID>) +
                                          lit<";">)> {};
  // A letter of a to f, a dash as a token of its own, and either with the
  // text up to a semicolon, read only after `runon:`.
  struct LETTER : terminal<cr<"a-f">> {};
  struct DASH : terminal<lit<"-">> {};
  struct RUNON : terminal<(cr<"a-f"> | lit<"-">)+many(cr<"^;">)> {};
  struct QUOTED : terminal<lit<"\""> + many(cr<R"(^"\r\n)">) + lit<"\"">> {};
  // Letters read only at the end of the text.
  struct TAIL : terminal<some(lit<"w">) + eof> {};
  struct END_GUARD : terminal<some(lit<"w">) + &(lit<";"> + eof)> {};
  struct END_PAIRS : terminal<some(lit<"wx">) + &(lit<";;"> + eof)> {};
  struct END_OTHER : terminal<some(lit<"wx">) + &(lit<";;"> + eof)> {};
  struct END_UTF8 : terminal<some(lit<"é">) + &(lit<"→"> + eof)> {};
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
            (lit<"tail:"> + (ref<TAIL> | lit<";">)) |
            (lit<"guardend:"> + append<&ast::Items::items>(create<ast::Item>(
                                    (assign<&ast::Item::name>(ref<END_GUARD>) |
                                     lit<"#">)+lit<";">))) |
            (lit<"guardpairs:"> + append<&ast::Items::items>(create<ast::Item>((
                                      assign<&ast::Item::name>(ref<END_PAIRS>) |
                                      lit<"#">)+lit<";;">))) |
            // Two tokens that end alike, told apart by the gap.
            (lit<"guardelect:"> +
             append<&ast::Items::items>(create<ast::Item>(
                 (gap::none + assign<&ast::Item::name>(ref<END_PAIRS>) +
                  lit<";;">) |
                 (gap::line + assign<&ast::Item::size>(ref<END_OTHER>) +
                  lit<";;">) |
                 (lit<"#"> + lit<";;">)))) |
            (lit<"guardutf8:"> + append<&ast::Items::items>(create<ast::Item>(
                                     (assign<&ast::Item::name>(ref<END_UTF8>) |
                                      lit<"#">)+lit<"→">))) |
            (lit<"quoted:"> + many(append<&ast::Items::items>(create<ast::Item>(
                                  (assign<&ast::Item::name>(ref<QUOTED>) |
                                   kw<"done">)+lit<";">)))) |
            // A `:` glued to the word behind it belongs to a name, before the
            // body, and any other to a line of the body.
            (lit<"style:"> +
             many(append<&ast::Items::items>(create<ast::Item>(
                 some(ref<ID> + option(lit<":"> + gap::none + ref<ID>)) +
                 lit<"{"> + many(ref<ID> + lit<":"> + kw<"done"> + lit<";">) +
                 lit<"}">)))) |
            (lit<"crossing:"> + append<&ast::Items::items>(create<ast::Item>(
                                    many(ref<LONG> | lit<"a">) +
                                    assign<&ast::Item::name>(lit<"x">)))) |
            // A literal `a` read only before `;c`, beside a name.
            (lit<"guard:"> +
             ((ref<ID> + lit<";"> + option(lit<"c"> | lit<"e">)) |
              (lit<"a", &lit<";c">> + lit<";"> + lit<"d">))) |
            (lit<"guard2:"> +
             ((ref<ID> + lit<";"> + lit<":"> + option(lit<"e">)) |
              (lit<"a", &lit<";:c">> + lit<";"> + lit<":"> + lit<"c"> +
               lit<"!">))) |
            (lit<"hide:"> + append<&ast::Items::items>(create<ast::Named>(
                                assign<&ast::Item::target>(ref<ID>) + lit<":"> +
                                assign<&ast::Named::target>(kw<"done">)))) |
            // A kind ends in one state, before a boolean token or one of the
            // words that token reads.
            (lit<"kind:"> +
             append<&ast::Items::items>(create<ast::Item>(
                 (lit<"="> + assign<&ast::Item::size>(ref<Kind>) +
                  assign<&ast::Item::flag>(ref<WHOLE>)) |
                 (lit<"-"> + assign<&ast::Item::size>(ref<Kind>) +
                  assign<&ast::Item::name>(ref<Word>))))) |
            // Keywords that open with a symbol no token reads alone, and a
            // token that ends with one.
            (lit<"symbol:"> + many(lit<"$done"> | lit<"@-done"> | lit<"~~$">)) |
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

}  // namespace twords
