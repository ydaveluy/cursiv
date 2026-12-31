// Documented, plain and inline boolean alternatives compete with identifiers.
// Beside them, `as` converts the text or the parts of what it reads.
#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>

#include "cursiv/grammar/GrammarSpec.hpp"
#include "cursiv/syntax-tree/AstNode.hpp"

namespace tbranch {

namespace ast {
enum class Size { none, small, large };
// A value of the user's that holds a `value` and an `error`, as a conversion
// result does, and is no conversion result.
struct Reading {
  std::optional<std::int32_t> value;
  std::string error;
};
// A name, or two links joined.
struct Link : cursiv::Extends<cursiv::AstNode> {
  Link* left = nullptr;
  string_view op;
  Link* right = nullptr;
  string_view name;
};
struct Item : cursiv::Extends<cursiv::AstNode> {
  string_view name;
  boolean flag = false;
  string_view other;
  Size size = Size::none;
  int32 count = 0;
  Link* link = nullptr;
  Reading reading;
};
struct Items : cursiv::Extends<cursiv::AstNode> {
  vector<Item*> items;
};
}  // namespace ast

// Answers otherwise at run time, as a `constexpr` function may: it is called,
// and not read as a value.
inline constexpr auto two_faced = [] {
  return std::is_constant_evaluated() ? 11 : 23;
};
inline constexpr auto count_parts = [](std::span<const std::string_view> p) {
  return static_cast<std::int32_t>(p.size());
};
inline constexpr auto text_length = [](std::string_view t) {
  return static_cast<std::int32_t>(t.size());
};
inline constexpr auto read_parts = [](std::span<const std::string_view> p) {
  return ast::Reading{static_cast<std::int32_t>(p.size()), {}};
};

struct Suite : cursiv::GrammarSpec {
  struct WS : terminal<some(s)> {};
  struct ID : terminal<cr<"a-zA-Z_"> + many(w)> {};
  static constexpr auto on = ikw<"TRUE">.doc<"Enables the feature.">();
  struct DocumentedBool : rule<as<true>(on) | as<false>(ikw<"FALSE">)> {};
  struct Bool : rule<as<true>(ikw<"TRUE">) | as<false>(ikw<"FALSE">)> {};
  // Two alternatives spell `s`: the first one written gives the value.
  struct Size : rule<as<ast::Size::small>(kw<"s"> | kw<"small">) |
                     as<ast::Size::large>(ikw<"S"> | ikw<"large">)> {};

  struct DocumentedItem
      : rule<create<ast::Item>(assign<&ast::Item::name>(ref<ID>) + lit<"="> +
                               (assign<&ast::Item::flag>(ref<DocumentedBool>) |
                                assign<&ast::Item::other>(ref<ID>)) +
                               lit<";">)> {};
  struct RuleItem
      : rule<create<ast::Item>(assign<&ast::Item::name>(ref<ID>) + lit<"="> +
                               (assign<&ast::Item::flag>(ref<Bool>) |
                                assign<&ast::Item::other>(ref<ID>)) +
                               lit<";">)> {};
  struct InlineItem : rule<create<ast::Item>(
                          assign<&ast::Item::name>(ref<ID>) + lit<"="> +
                          (assign<&ast::Item::flag>(as<true>(ikw<"TRUE">) |
                                                    as<false>(ikw<"FALSE">)) |
                           assign<&ast::Item::other>(ref<ID>)) +
                          lit<";">)> {};
  // A misspelled boolean is repaired when only its words are expected.
  struct FlagItem
      : rule<create<ast::Item>(
            assign<&ast::Item::name>(ref<ID>) +
            ((lit<"!"> + assign<&ast::Item::flag>(ref<Bool>)) |
             (lit<"~"> + assign<&ast::Item::flag>(ref<DocumentedBool>)) |
             (lit<"*"> + assign<&ast::Item::flag>(as<true>(ikw<"TRUE">) |
                                                  as<false>(ikw<"FALSE">))) |
             (lit<"?"> + assign<&ast::Item::flag>(as<true>(ikw<"YES">) |
                                                  as<false>(ikw<"NO">)))) +
            lit<";">)> {};
  // The text or the parts, in place and through a data rule.
  struct NUM : terminal<some(d)> {};
  struct Measure : rule<as<text_length>(lit<"("> + ref<ID> + lit<")">) |
                        as<count_parts>(lit<"["> + many(ref<ID>) + lit<"]">)> {
  };
  struct CountItem
      : rule<create<ast::Item>(
            assign<&ast::Item::name>(ref<ID>) +
            ((lit<"#"> +
              assign<&ast::Item::count>(as<count_parts>(some(ref<ID>)) |
                                        as<std::int32_t>(ref<NUM>))) |
             (lit<"%"> + assign<&ast::Item::count>(ref<Measure>)) |
             (lit<"@"> +
              assign<&ast::Item::reading>(as<read_parts>(some(ref<ID>))))) +
            lit<";">)> {};
  // A choice of values behind a condition adds a record of its own where a
  // repair leaves a token beside the value, and passes on the value it read.
  struct Switch : rule<as<true>(ikw<"ON">) | as<false>(ikw<"OFF">)> {};
  struct Gated : rule<!lit<"%"> + (ref<DocumentedBool> | ref<Switch>)> {};
  struct GatedItem : rule<create<ast::Item>(
                         assign<&ast::Item::name>(ref<ID>) + lit<"="> +
                         assign<&ast::Item::flag>(ref<Gated>) + lit<";">)> {};
  struct NEG : terminal<lit<"-"> + some(d)> {};
  struct GatedInlineItem
      : rule<create<ast::Item>(
            assign<&ast::Item::name>(ref<ID>) + lit<"="> +
            assign<&ast::Item::count>(!lit<"%"> + (ref<NUM> | ref<NEG>)) +
            lit<";">)> {};
  struct FACED : terminal<as<two_faced>(kw<"faced">)> {};
  struct FacedItem : rule<create<ast::Item>(
                         assign<&ast::Item::name>(ref<ID>) +
                         assign<&ast::Item::count>(ref<FACED>) + lit<";">)> {};
  struct SizeItem : rule<create<ast::Item>(
                        assign<&ast::Item::name>(ref<ID>) + lit<":"> +
                        assign<&ast::Item::size>(ref<Size>) + lit<";">)> {};
  // A left recursion of one record, handed to the item past a test that its
  // first token answers.
  struct LinkName : rule<create<ast::Link>(assign<&ast::Link::name>(ref<ID>))> {
  };
  struct Chain : infix<LinkName, ast::Link, left(lit<".">)> {};
  struct LinkItem : rule<create<ast::Item>(
                        kw<"do"> + !lit<";"> +
                        assign<&ast::Item::link>(ref<Chain>) + lit<"!">)> {};
  // One state ends `Mark` whatever stands before it. Built with `LALR`, it
  // joins the words that may follow, and the stack tells which one is read.
  struct HEX : terminal<some(cr<"a-f">)> {};
  struct LOW : terminal<some(cr<"a-h">)> {};
  struct Twos : rule<some(lit<"2">)> {};
  struct Mark : rule<create<ast::Link>(lit<"1"> + ref<Twos>)> {};
  struct MarkItem
      : rule<create<ast::Item>((lit<"("> + assign<&ast::Item::link>(ref<Mark>) +
                                assign<&ast::Item::name>(kw<"if">)) |
                               (lit<"["> + assign<&ast::Item::link>(ref<Mark>) +
                                assign<&ast::Item::other>(ref<ID>)) |
                               (lit<"<"> + assign<&ast::Item::link>(ref<Mark>) +
                                assign<&ast::Item::name>(ref<HEX>)) |
                               (lit<"{"> + assign<&ast::Item::link>(ref<Mark>) +
                                assign<&ast::Item::name>(ref<LOW>)) |
                               (lit<"#"> + assign<&ast::Item::link>(ref<Mark>) +
                                assign<&ast::Item::name>(lit<"be">)))> {};
  // The answer of a condition turns on the words that may follow: its states
  // are joined only where they agree on it.
  struct Asked : rule<create<ast::Link>(lit<"="> + !(lit<"be"> + ref<LOW>))> {};
  struct AskedItem : rule<create<ast::Item>(
                         (lit<"("> + assign<&ast::Item::link>(ref<Asked>) +
                          assign<&ast::Item::other>(ref<LOW>)) |
                         (lit<"["> + assign<&ast::Item::link>(ref<Asked>) +
                          assign<&ast::Item::other>(lit<"be">) + lit<"be">))> {
  };
  // The condition holds, and what follows reads its word in parts.
  struct PartsItem
      : rule<create<ast::Item>(
            (&(ref<ID> +
               lit<"(">)+((!lit<"ab"> + ref<ID>) |
                          (lit<"a"> + assign<&ast::Item::other>(lit<"b">))) +
             lit<"(">) |
            (lit<"a"> + assign<&ast::Item::other>(lit<"x">)))> {};
  // The state after a name also ends the one a `;` implied at a line end
  // follows.
  struct Called : rule<create<ast::Link>(assign<&ast::Link::name>(ref<ID>)) |
                       create<ast::Link>(
                           assign<&ast::Link::name>(ref<ID>) + lit<"("> +
                           assign<&ast::Link::right>(ref<Called>) + lit<")">)> {
  };
  struct EndedItem
      : rule<create<ast::Item>(assign<&ast::Item::link>(ref<Called>) +
                               implied(lit<";">, gap::line | eof)) |
             create<ast::Item>(
                 kw<"do"> + assign<&ast::Item::link>(ref<Called>) + lit<";">)> {
  };
  // Two readings of a sum meet on one state, and the word after the second one
  // tells that the first was read too far.
  struct Sum;
  struct Head;
  struct Leaf : rule<create<ast::Link>(assign<&ast::Link::name>(ref<ID>)) |
                     create<ast::Link>(lit<"a">)> {};
  struct Run
      : rule<ref<Leaf> |
             create<ast::Link>(lit<"+"> + assign<&ast::Link::right>(ref<Sum>)) |
             create<ast::Link>(assign<&ast::Link::left>(ref<Run>) +
                               assign<&ast::Link::right>(ref<Leaf>))> {};
  struct Less
      : rule<ref<Run> |
             create<ast::Link>(assign<&ast::Link::left>(ref<Leaf>) + lit<"-"> +
                               assign<&ast::Link::right>(ref<Less>))> {};
  struct Sum
      : rule<ref<Less> | create<ast::Link>(assign<&ast::Link::left>(ref<Head>) +
                                           lit<"-">)> {};
  struct Head : rule<ref<Sum>> {};
  struct Whole
      : rule<create<ast::Link>(lit<"@"> + assign<&ast::Link::right>(ref<Sum>) +
                               lit<",">)> {};
  struct SumItem
      : rule<create<ast::Item>(assign<&ast::Item::link>(ref<Whole>))> {};
  struct Root
      : rule<create<ast::Items>(
            (lit<"sum:"> + many(append<&ast::Items::items>(ref<SumItem>))) |
            (lit<"ended:"> + many(append<&ast::Items::items>(ref<EndedItem>))) |
            (lit<"doc:"> +
             many(append<&ast::Items::items>(ref<DocumentedItem>))) |
            (lit<"rule:"> + many(append<&ast::Items::items>(ref<RuleItem>))) |
            (lit<"inline:"> +
             many(append<&ast::Items::items>(ref<InlineItem>))) |
            (lit<"size:"> + many(append<&ast::Items::items>(ref<SizeItem>))) |
            (lit<"faced:"> + many(append<&ast::Items::items>(ref<FacedItem>))) |
            (lit<"flag:"> + many(append<&ast::Items::items>(ref<FlagItem>))) |
            (lit<"gated:"> + many(append<&ast::Items::items>(ref<GatedItem>))) |
            (lit<"gatedinline:"> +
             many(append<&ast::Items::items>(ref<GatedInlineItem>))) |
            (lit<"count:"> + many(append<&ast::Items::items>(ref<CountItem>))) |
            (lit<"mark:"> + many(append<&ast::Items::items>(ref<MarkItem>))) |
            (lit<"asked:"> + many(append<&ast::Items::items>(ref<AskedItem>))) |
            (lit<"parts:"> + many(append<&ast::Items::items>(ref<PartsItem>))) |
            (lit<"link:"> + many(append<&ast::Items::items>(ref<LinkItem>))))> {
  };
  using entry = Root;
  using ignored = WS;
};

}  // namespace tbranch
