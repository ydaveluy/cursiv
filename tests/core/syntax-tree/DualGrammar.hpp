#pragma once

// Distinct first tokens select the keyword, AST and converter cases.

#include <concepts>
#include <cstdint>
#include <string_view>

#include "cursiv/grammar/GrammarSpec.hpp"
#include "cursiv/syntax-tree/AstNode.hpp"

namespace tdual {

enum class Mode { unset, enable, off, signal, slow, v1, c1, b1, bx, k1e1, q1z, v東, vÉ, d1, f1, g1 };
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

// A case-insensitive grammar whose token spells a word in several literals:
// tests between or around them, repeats and choices among them, beside
// characters no literal reads.
struct Spelled : cursiv::GrammarSpec {
  static constexpr bool case_insensitive = true;
  struct WS : terminal<some(s)> {};
  struct Split : terminal<(lit<"sl"> + (lit<"ow"> | some(cr<"0-9">))) |
                          (lit<"o"> + !lit<"x"> + lit<"ff">) |
                          (lit<"s"> + some(lit<"i">) + (lit<"gnal"> | lit<"gn">)) |
                          (((lit<"en"> + many(cr<"0-9">) + lit<"able">) | lit<"on">) + &lit<"]">) |
                          some(cr<"A-Z">)> {};
  struct Root : rule<create<Word>(assign<&Word::mode>(ref<Split>))> {};
  using entry = Root;
  using ignored = WS;
};

// A case-insensitive grammar that spells a word in literals with a letter
// case and characters without one, read by a literal, a class, `any`, a byte,
// an echo or `through`, in a rule or a token; and a token of both kinds that
// no enum reads.
struct Versioned : cursiv::GrammarSpec {
  static constexpr bool case_insensitive = true;
  struct WS : terminal<some(s)> {};
  struct Version : rule<lit<"v"> + lit<"1">> {};
  struct Classed : terminal<lit<"c"> + cr<"a-z0-9">> {};
  struct Anything : terminal<lit<"v"> + any> {};
  struct Byte : terminal<lit<"b"> + byte> {};
  struct Echoed : terminal<lit<"k"> + mark<Tag>(cr<"0-9">) + lit<"e"> + same<Tag>> {};
  struct Through : terminal<through(lit<"q">, lit<"z">)> {};
  struct Named : terminal<lit<"n"> + cr<"a-z0-9">> {};
  struct DTok : terminal<lit<"d"> + cr<"0-9">> {};
  struct DWrap : rule<ref<DTok>> {};
  struct FTok : terminal<lit<"f"> + cr<"0-9">> {};
  struct GTok : terminal<as<Mode>(lit<"g"> + cr<"0-9">)> {};
  struct Root : rule<create<Word>(assign<&Word::mode>(ref<Version>) |
                                  (lit<"t"> + assign<&Word::mode>(ref<Classed>)) |
                                  (lit<"a"> + assign<&Word::mode>(ref<Anything>)) |
                                  (lit<"y"> + assign<&Word::mode>(ref<Byte>)) |
                                  (lit<"e"> + assign<&Word::mode>(ref<Echoed>)) |
                                  assign<&Word::mode>(ref<Through>) |
                                  (lit<"o"> + assign<&Word::name>(ref<Named>)) |
                                  (lit<"w"> + assign<&Word::mode>(ref<DWrap>)) |
                                  (lit<"x"> + assign<&Word::mode>(as<Mode>(ref<FTok>))) |
                                  (lit<"u"> + assign<&Word::mode>(ref<GTok>)))> {};
  using entry = Root;
  using ignored = WS;
};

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

  struct Register : terminal<ikw<"enable">.doc<"Turns it on.">() |
                             kw<"enable">.doc<"Exact spelling.">() | kw<"off"> |
                             kw<"off">.doc<"Turns it off.">() |
                             kw<"signal">.doc<"First.">() | kw<"signal">.doc<"Second.">() |
                             kw<"signal">.doc<"Third.">() | kw<"SLOW">> {};
  // Tokens read by folded words only: a word and a lookahead, and a word
  // converted explicitly. Then folded words beside an exact one, tested in
  // their branch or around the choice.
  struct Signal : terminal<ikw<"signal"> + &lit<" ">> {};
  struct Slow : terminal<as<Mode>(ikw<"slow">)> {};
  struct Paced : terminal<(ikw<"signal"> + &lit<" ">) | kw<"off">> {};
  struct Gated : terminal<(ikw<"slow"> | kw<"off">) + &lit<" ">> {};
  // A token that reads itself again through several tests.
  struct Looped : terminal<(ikw<"slow"> + &lit<" ">) | kw<"off"> | (!lit<"x1"> + ref<Looped>) |
                           (!lit<"x2"> + ref<Looped>) | (!lit<"x3"> + ref<Looped>) |
                           (!lit<"x4"> + ref<Looped>) | (!lit<"x5"> + ref<Looped>) |
                           (!lit<"x6"> + ref<Looped>) | (!lit<"x7"> + ref<Looped>) |
                           (!lit<"x8"> + ref<Looped>)> {};
  // Two tokens that read each other, the first entered from the other's arm.
  struct Cycled;
  struct Recycled : terminal<!lit<"z"> + ref<Cycled>> {};
  struct Cycled : terminal<(ikw<"slow"> + &lit<" ">) | ref<Recycled>> {};
  struct Crossed : terminal<ref<Recycled> | (!lit<"S"> + ref<Cycled>) | kw<"off">> {};
  // A folded word read only through a cycle that also reads an exact word,
  // beside another folded word read directly.
  struct Bounced;
  struct Bouncing : terminal<ikw<"signal"> | kw<"SLOW"> | (!lit<"S"> + ref<Bounced>)> {};
  struct Bounced : terminal<ikw<"slow"> | (!lit<"b"> + ref<Bouncing>)> {};
  // A repeated folded word, beside a word whose exact part keeps its case.
  struct Mixed : terminal<some(ikw<"slow">) | (lit<"o"> + ikw<"ff">)> {};
  // A folded word the matcher marks.
  struct Marked : terminal<mark<Tag>(ikw<"slow">)> {};
  struct Documented
      : rule<create<Word>((ikw<"events">.doc<"Opens the events.">() |
                           kw<"state">.doc<"Names a state.">() |
                           lit<"a\0b">.doc<"binary\0literal">() | assign<&Word::mode>(ref<Register>) |
                           (kw<"mode"> + (assign<&Word::mode>(ref<Signal>) |
                                          assign<&Word::mode>(ref<Slow>))) |
                           (kw<"pace"> + assign<&Word::mode>(ref<Paced>)) |
                           (kw<"gate"> + assign<&Word::mode>(ref<Gated>)) |
                           (kw<"loop"> + assign<&Word::mode>(ref<Looped>)) |
                           (kw<"cross"> + assign<&Word::mode>(ref<Crossed>)) |
                           (kw<"bounce"> + assign<&Word::mode>(ref<Bouncing>)) |
                           (kw<"mixed"> + assign<&Word::mode>(ref<Mixed>)) |
                           (kw<"marked"> + assign<&Word::mode>(ref<Marked>))) +
                          assign<&Word::name>(ref<ID>))> {};

  // Words with a text per use: two rules that part only after the name, two uses
  // in one rule, the arms of a data rule, a use that writes a member, an optional
  // use and a repeated one, and a use with no text.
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
  struct Others : rule<create<Word>(kw<"other"> +
                                    option(kw<"enable">.doc<"Allows this declaration.">()) +
                                    option(kw<"opt">.doc<"Perhaps.">()) +
                                    option(kw<"rep">.doc<"Once more.">()) +
                                    ikw<"HIGH">.doc<"Tall.">() +
                                    kw<"low">.doc<"Short.">() +
                                    assign<&Word::name>(
                                        kw<"named">.doc<"Called.">()))> {};

  // A repeated use that a condition reads before the rule does.
  struct Ahead
      : rule<create<Word>(kw<"ahead"> +
                          option(&(some(kw<"rep">.doc<"Ahead.">()) + lit<"!">) + lit<"?">) +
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

  struct Converted : rule<assign<&N::n>(ref<HEX>) |
                          (kw<"dec"> + assign<&N::n>(ref<DEC>)) |
                          (kw<"ten"> + assign<&N::n>(ref<TEN>))> {};

  struct Root
      : rule<ref<Documented> | ref<Reflected> | ref<Quoted> | ref<Owner> |
             ref<Converted> | ref<Declared> | ref<TwinA> | ref<TwinB> |
             ref<Twice> | ref<Uses> | ref<Others> | ref<Toned> | ref<Ahead> |
             (kw<"split"> + section<Spelled>(lit<"[">, lit<"]">)) |
             (kw<"version"> + section<Versioned>(lit<"[">, lit<"]">))> {};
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
