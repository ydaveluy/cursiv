#pragma once

// Distinct first tokens select the keyword, AST and converter cases.

#include <concepts>
#include <cstdint>
#include <string_view>

#include "cursiv/grammar/GrammarSpec.hpp"
#include "cursiv/syntax-tree/AstNode.hpp"

namespace tdual {

enum class Mode { unset, enable, off, signal, slow };
struct Tag {};

struct Word : cursiv::Extends<cursiv::AstNode> {
  string_view name;
  Mode mode = Mode::unset;
};

struct Child : cursiv::Extends<cursiv::AstNode> {
  string_view name;
};
struct Base : cursiv::Extends<cursiv::AstNode> {
  Child* head = nullptr;
  reference<Child> target;
};
struct Derived : cursiv::Extends<Base> {
  variant<Child*, int64> choice;
  optional<Child*> tail;
  vector<Child*> items;
  optional<multi_reference<Child>> links;
};

struct Str : cursiv::Extends<cursiv::AstNode> {
  string_view text;
};

struct Item : cursiv::Extends<cursiv::AstNode> {
  string_view name;
};
struct Mark : cursiv::Extends<cursiv::AstNode> {};
struct Doc : cursiv::Extends<cursiv::AstNode> {
  vector<Item*> items;
  boolean locked = false;
  optional<Mark*> mark;
};

struct N : cursiv::Extends<cursiv::AstNode> {
  uint64 n = 0;
};

struct Decl : cursiv::Extends<cursiv::AstNode> {
  string_view name;
};
struct Function : cursiv::Extends<Decl> {};

struct G : cursiv::GrammarSpec {
  struct WS : terminal<some(s)> {};
  struct ID : terminal<some(cr<"a-z">)> {};
  // Excludes the quote, the backslash, CR, LF and U+2028: a class of code
  // points, whose backslash is the one the bytes would read.
  struct STR
      : terminal<lit<"'"> + many(cr<R"(^'\\\r\n\u2028)"> | (lit<"\\"> + any)) +
                 lit<"'">> {};
  // A hidden record: kept in the tree, unlike `ignored`'s raw trivia, so a
  // rule name can still find it.
  struct NOTE : terminal<lit<"#"> + many(cr<R"(^\n)">)> {};
  // One terminal per shape an override takes, all three spelled the same.
  static constexpr auto hex_conv = [](std::string_view t) {
    return t.size() * 1000;
  };
  struct HEX : terminal<as<hex_conv>(lit<"0x"> + some(cr<"0-9a-fA-F">))> {};
  struct DEC : terminal<as<hex_conv>(lit<"0x"> + some(cr<"0-9a-fA-F">))> {};
  struct TEN : terminal<as<hex_conv>(lit<"0x"> + some(cr<"0-9a-fA-F">))> {};

  struct Register
      : terminal<ikw<"enable">.doc<"Turns it on.">() |
                 kw<"enable">.doc<"Exact spelling.">() | kw<"off"> |
                 kw<"off">.doc<"Turns it off.">() |
                 kw<"signal">.doc<"First.">() | kw<"signal">.doc<"Second.">() |
                 kw<"signal">.doc<"Third.">() | kw<"SLOW">> {};
  // Tokens read by folded words only: a word and a lookahead, a word
  // converted explicitly, and a word the matcher marks.
  struct Signal : terminal<ikw<"signal"> + &lit<" ">> {};
  struct Slow : terminal<as<Mode>(ikw<"slow">)> {};
  struct Marked : terminal<mark<Tag>(ikw<"slow">)> {};
  struct Documented
      : rule<create<Word>((ikw<"events">.doc<"Opens the events.">() |
                           kw<"state">.doc<"Names a state.">() |
                           lit<"a\0b">.doc<"binary\0literal">() |
                           assign<&Word::mode>(ref<Register>) |
                           (kw<"mode"> + (assign<&Word::mode>(ref<Signal>) |
                                          assign<&Word::mode>(ref<Slow>))) |
                           (kw<"marked"> + assign<&Word::mode>(ref<Marked>))) +
                          assign<&Word::name>(ref<ID>))> {};

  // Words with a text per use: two rules that part only after the name, two
  // uses in one rule, the arms of a data rule, a use that writes a member, an
  // optional use and a repeated one, and a use with no text.
  struct TwinA : rule<create<Word>(kw<"twin">.doc<"First twin.">() +
                                   assign<&Word::name>(ref<ID>) + lit<"!">)> {};
  struct TwinB : rule<create<Word>(kw<"twin">.doc<"Second twin.">() +
                                   assign<&Word::name>(ref<ID>) + lit<"?">)> {};
  struct Twice : rule<create<Word>(kw<"twice">.doc<"Opens.">() +
                                   assign<&Word::name>(ref<ID>) +
                                   kw<"twice">.doc<"Closes.">())> {};
  struct Level : rule<ikw<"high">.doc<"High.">() | kw<"low">.doc<"Low.">()> {};
  struct Uses
      : rule<create<Word>(kw<"use"> + kw<"twin"> +
                          option(kw<"opt">.doc<"May\0be.">()) +
                          many(kw<"rep">.doc<"Again.">()) +
                          (assign<&Word::name>(ref<Level>) |
                           assign<&Word::name>(kw<"named">.doc<"Named.">())))> {
  };
  struct Others : rule<create<Word>(
                      kw<"other"> +
                      option(kw<"enable">.doc<"Allows this declaration.">()) +
                      option(kw<"opt">.doc<"Perhaps.">()) +
                      option(kw<"rep">.doc<"Once more.">()) +
                      ikw<"HIGH">.doc<"Tall.">() + kw<"low">.doc<"Short.">() +
                      assign<&Word::name>(kw<"named">.doc<"Called.">()))> {};

  // A repeated use that a condition reads before the rule does.
  struct Ahead
      : rule<create<Word>(
            kw<"ahead"> +
            option(&(some(kw<"rep">.doc<"Ahead.">()) + lit<"!">)+lit<"?">) +
            some(kw<"rep">.doc<"Ahead.">()) + assign<&Word::name>(ref<ID>))> {};

  struct ChildR : rule<kw<"child"> + assign<&Child::name>(ref<ID>)> {};
  struct Reflected
      : rule<create<Derived> + assign<&Base::head>(ref<ChildR>) +
             assign<&Derived::choice>(ref<ChildR>) +
             option(kw<"tail"> + assign<&Derived::tail>(ref<ChildR>)) +
             many(kw<"item"> + append<&Derived::items>(ref<ChildR>)) +
             option(kw<"target"> + assign<&Base::target>(ref<ID>)) +
             option(kw<"links"> + assign<&Derived::links>(ref<ID>))> {};

  struct Quoted : rule<create<Str> + assign<&Str::text>(ref<STR>)> {};
  // A data rule's word written to a member that names nothing.
  struct Toned
      : rule<create<Str>(kw<"tone"> + assign<&Str::text>(ref<Level>))> {};

  struct ItemR : rule<create<Item> + assign<&Item::name>(ref<ID>)> {};
  struct MarkR : rule<create<Mark> + kw<"mark">> {};
  // `item` is spelled at root level, outside the owned child: the keyword
  // walk stops at an owned boundary, so a keyword inside `ItemR` would be
  // the Item's to find, not the root's.
  struct Owner : rule<create<Doc> + kw<"doc"> +
                      option(flag<&Doc::locked>(kw<"locked">)) +
                      option(assign<&Doc::mark>(ref<MarkR>)) +
                      many(kw<"item"> + append<&Doc::items>(ref<ItemR>))> {};

  // The create comes after the write and keeps it.
  struct Declared : rule<kw<"fn"> + assign<&Decl::name>(ref<ID>) +
                         create<Function>(lit<"("> + lit<")">)> {};

  struct Converted
      : rule<assign<&N::n>(ref<HEX>) | (kw<"dec"> + assign<&N::n>(ref<DEC>)) |
             (kw<"ten"> + assign<&N::n>(ref<TEN>))> {};

  struct Root
      : rule<ref<Documented> | ref<Reflected> | ref<Quoted> | ref<Owner> |
             ref<Converted> | ref<Declared> | ref<TwinA> | ref<TwinB> |
             ref<Twice> | ref<Uses> | ref<Others> | ref<Toned> | ref<Ahead>> {};
  using entry = Root;
  using ignored = WS;
  using hidden = list<NOTE>;
};

// A chain of three over G: HEX keeps the base's converter under a new body,
// DEC names a bare target, and TEN keeps the middle grammar's converter and
// type under the last one's body.
struct D1 : cursiv::extends<G> {
  static constexpr auto tens_conv = [](std::string_view t) {
    return static_cast<std::uint32_t>(t.size() * 10);
  };
  using overrides =
      list<replace<G::TEN,
                   terminal<as<tens_conv>(lit<"0x"> + some(cr<"0-9a-fA-F">))>>>;
};
struct D2 : cursiv::extends<D1> {
  using overrides =
      list<replace<G::HEX, terminal<lit<"0X"> + some(cr<"0-9a-fA-F">)>>,
           replace<G::DEC, terminal<as<std::uint64_t>(some(cr<"0-9">))>>,
           replace<G::TEN, terminal<lit<"0Y"> + some(cr<"0-9a-fA-F">)>>>;
};

}  // namespace tdual
