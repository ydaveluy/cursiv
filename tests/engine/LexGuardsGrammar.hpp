#pragma once

// Guards that decide where a token ends: word boundaries, passable refusals,
// and assertions that let a longer token read over a shorter one.

#include "cursiv/grammar/GrammarSpec.hpp"
#include "cursiv/syntax-tree/AstNode.hpp"

namespace tlexguards {

struct Doc : cursiv::Extends<cursiv::AstNode> {
  vector<string_view> items;
};

struct Link : cursiv::Extends<cursiv::AstNode> {
  string_view from;
  string_view to;
};
struct Links : cursiv::Extends<cursiv::AstNode> {
  vector<Link*> links;
};

// A name ends before `->` or `=>` and goes on before `-` or `=`. `->` stands
// only before a letter, and `=>` asserts its `>` before reading it.
struct Overtake : cursiv::GrammarSpec {
  struct NAME : terminal<some(cr<"a-z">)> {};
  struct ARROW : terminal<lit<"->", ref<NAME>>> {};
  struct FAT : terminal<lit<"="> + &lit<">"> + lit<">">> {};
  struct Step : rule<create<Link>(assign<&Link::from>(ref<NAME>) +
                                  option((lit<"-"> | lit<"=">)+lit<">"> +
                                         assign<&Link::to>(ref<NAME>)))> {};
  struct Root
      : rule<create<Links>(
            (kw<"arrow"> + append<&Links::links>(ref<Step>) + ref<ARROW> +
             append<&Links::links>(ref<Step>)) |
            (kw<"fat"> + append<&Links::links>(ref<Step>) + ref<FAT> +
             append<&Links::links>(ref<Step>)) |
            (kw<"pair"> + append<&Links::links>(ref<Step>) + lit<";">))> {};
};

// One text read as several terminals, some only where another does not follow:
// after the same name, each place tries its own first.
struct Tied : cursiv::GrammarSpec {
  struct NAME : terminal<some(cr<"a-z">)> {};
  struct From
      : rule<create<Link>(assign<&Link::from>(ref<NAME>) + option(lit<"!">))> {
  };
  struct To : rule<create<Link>(assign<&Link::to>(ref<NAME>))> {};
  struct Asked : rule<ref<From> + option(lit<"?">)> {};
  struct LOW : terminal<cr<"1-6">> {};
  struct MID : terminal<cr<"0-7">> {};
  struct HIGH : terminal<cr<"0-8">> {};
  struct FEW : terminal<cr<"A-F">> {};
  struct MORE : terminal<cr<"A-G">> {};
  struct MOST : terminal<cr<"A-H">> {};
  struct Run : rule<create<Links>(
                   append<&Links::links>(ref<To>) +
                   option((ref<FEW> + append<&Links::links>(ref<To>)) |
                          (ref<MORE> + append<&Links::links>(ref<From>))))> {};
  struct Dot : rule<create<Link>(assign<&Link::from>(ref<NAME>) + lit<".">)> {};
  static constexpr auto Plain = lit<"|"> + append<&Links::links>(ref<From>);
  static constexpr auto Guarded =
      lit<"|", !cr<"=">> + append<&Links::links>(ref<To>);
  static constexpr auto High = ref<HIGH> + append<&Links::links>(ref<To>);
  static constexpr auto Mid = ref<MID> + append<&Links::links>(ref<Dot>);
  struct Root
      : rule<create<Links>(
                 (kw<"plain"> + append<&Links::links>(ref<From>) +
                  (Plain | Guarded)) |
                 (kw<"guarded"> + append<&Links::links>(ref<From>) +
                  (Guarded | Plain)) |
                 (kw<"single"> + append<&Links::links>(ref<From>) + Plain) |
                 (kw<"first"> + append<&Links::links>(ref<From>) +
                  lit<"/", !cr<"&=">> + append<&Links::links>(ref<From>)) |
                 (kw<"asked"> + append<&Links::links>(ref<Asked>) +
                  ((lit<"/", !cr<"=">> + append<&Links::links>(ref<To>)) |
                   (lit<"/", !cr<"|=">> + append<&Links::links>(ref<From>)))) |
                 (kw<"high"> + append<&Links::links>(ref<From>) +
                  (High | Mid)) |
                 (kw<"low"> + append<&Links::links>(ref<From>) +
                  (High | Mid |
                   (ref<LOW> + append<&Links::links>(ref<From>))))) |
             (kw<"run"> + ref<Run>) |
             (kw<"run"> + create<Links>(append<&Links::links>(ref<Dot>))) |
             (kw<"runs"> + ref<Run> + ref<MOST> +
              append<&Links::links>(ref<Dot>))> {};
};

// One letter read as several terminals after `e` or `t`, which end alike in
// every place: only the place after them tells the terminal.
struct Kept : cursiv::GrammarSpec {
  struct A : terminal<cr<"a">> {};
  struct AD : terminal<cr<"ad">> {};
  struct ACD : terminal<cr<"acd">> {};
  struct ABCD : terminal<cr<"a-d">> {};
  struct X : terminal<cr<"x">> {};
  struct XY : terminal<cr<"xy">> {};
  struct XZ : terminal<cr<"xz">> {};
  struct XYZ : terminal<cr<"x-z">> {};
  struct Short : rule<create<Link>(assign<&Link::from>(lit<"e">))> {};
  struct Long : rule<create<Link>(assign<&Link::from>(lit<"e">) + lit<"w">)> {};
  struct Both : rule<lit<"b"> + (ref<Short> | ref<Long>)> {};
  struct End : rule<lit<"t">> {};
  struct Part
      : rule<create<Link>(ref<End> + option(assign<&Link::to>(ref<XYZ>)))> {};
  struct Root
      : rule<create<Links>(
            (kw<"one"> + ((ref<A> + lit<"!">) | (ref<ABCD> + lit<"?">) |
                          (ref<ACD> + lit<".">))) |
            (kw<"two"> + ((append<&Links::links>(ref<Short>) + ref<A>) |
                          append<&Links::links>(ref<Long>))) |
            (kw<"three"> + ((append<&Links::links>(ref<Short>) +
                             ((ref<ACD> + lit<"!">) | (ref<AD> + lit<".">))) |
                            append<&Links::links>(ref<Long>))) |
            (kw<"four"> + ref<X>) | (kw<"five"> + ref<XYZ>) |
            (kw<"six"> + ((append<&Links::links>(ref<Part>) +
                           (ref<XY> | (ref<XZ> + lit<".">))) |
                          (lit<"t"> + lit<"w">))) |
            (kw<"seven"> + append<&Links::links>(ref<Part>) + ref<X>) |
            (kw<"eight"> + append<&Links::links>(ref<Both>) + ref<A>) |
            (kw<"nine"> + append<&Links::links>(ref<Both>) +
             ((ref<ACD> + lit<"!">) | (ref<AD> + lit<".">))))> {};
};

struct Main : cursiv::GrammarSpec {
  // Every character but a blank or `;` continues a word.
  static constexpr auto word_boundary = ~cr<" ;">;
  struct WS : terminal<some(cr<" ">)> {};
  // The keyword ends before a blank or `;`, the literal before anything else:
  // two tokens, whichever the grammar names first.
  struct Ended : rule<kw<"go"> + lit<";">> {};
  struct Running : rule<lit<"go", !cr<" ;">> + lit<"!">> {};
  // `if` is refused behind `x` unless a letter follows it. A match may end on
  // `if`, or read one more letter where `λ` does not follow.
  struct WORD : terminal<lit<"x"> + !lit<"if", !cr<"a-z">> + cr<"a-z"> +
                         cr<"a-z"> + option(cr<"a-z"> + !cr<"λ">)> {};
  struct TAIL : terminal<cr<"a-z"> + cr<"λ">> {};
  // More scalars of one width than a recognizer tests one by one, none next to
  // another: `u` stands before one of them, `v` before `q` where none follows.
  static constexpr auto Scalars = cr<"αγεηιμοςυχωБГЕЗЙЛНПСУХЧЩЫЭЯбгезйлнпсух">;
  struct CHOSEN : terminal<lit<"u"> + &Scalars + some(cr<"^ ;">)> {};
  struct UNCHOSEN
      : terminal<lit<"v"> + &(lit<"q"> + !Scalars) + some(cr<"^ ;">)> {};
  // As many words, each one let pass by a letter behind it.
  template <cursiv::str W>
  static constexpr auto Passable = lit<W, !cr<"a-z">>;
  struct UNWORDED
      : terminal<lit<"w"> +
                 &(lit<"q"> +
                   !(Passable<"a0"> | Passable<"a1"> | Passable<"a2"> |
                     Passable<"a3"> | Passable<"a4"> | Passable<"a5"> |
                     Passable<"a6"> | Passable<"a7"> | Passable<"a8"> |
                     Passable<"a9"> | Passable<"b0"> | Passable<"b1"> |
                     Passable<"b2"> | Passable<"b3"> | Passable<"b4"> |
                     Passable<"b5"> | Passable<"b6"> | Passable<"b7"> |
                     Passable<"b8"> | Passable<"b9"> | Passable<"c0"> |
                     Passable<"c1"> | Passable<"c2"> | Passable<"c3"> |
                     Passable<"c4"> | Passable<"c5"> | Passable<"c6"> |
                     Passable<"c7"> | Passable<"c8"> | Passable<"c9"> |
                     Passable<"d0"> | Passable<"d1"> | Passable<"d2">)) +
                 some(cr<"^ ;">)> {};
  struct Root : rule<create<Doc>(many(append<&Doc::items>(
                    ref<Ended> | ref<Running> | ref<WORD> | ref<TAIL> |
                    ref<CHOSEN> | ref<UNCHOSEN> | ref<UNWORDED>)))> {};
  struct Case : rule<ref<Root> | (lit<"overtake:"> + ref<Overtake::Root>) |
                     (lit<"tied:"> + ref<Tied::Root>) |
                     (lit<"kept:"> + ref<Kept::Root>)> {};
  using entry = Case;
  using ignored = WS;
};

// A token that starts with a blank behind an assertion: the blanks in front
// of `!` are its own, not an ignored run crossed ahead of the token. A tab is
// dropped alone, and with the `!` behind it.
struct BlankHead : cursiv::GrammarSpec {
  static constexpr auto word_boundary = w | cr<":α">;
  struct Tail : terminal<cr<"0-?">> {};
  struct Greek : terminal<cr<"α-γ">> {};
  struct WS : terminal<some(cr<" "> | (lit<"&\n"> + &cr<"a-z">)) | lit<"\n">> {
  };
  struct TAB : terminal<lit<"\t">> {};
  struct TABBED : terminal<lit<"\t!">> {};
  struct NAME : terminal<some(cr<"a-z">)> {};
  struct KEY : terminal<ref<NAME> + &(many(lit<" ">) + lit<":">)> {};
  struct BREAK : terminal<lit<"\n"> + &(many(lit<" ">) + ref<NAME>)> {};
  struct BANG : terminal<&lit<" "> + some(cr<" ">) + lit<"!">> {};
  struct HEAD : terminal<lit<"<"> + ref<NAME> + lit<">"> +
                         &(many(lit<" ">) + lit<"::=">)> {};
  struct GET : terminal<lit<"get"> + &(some(lit<" ">) + cr<"a-z">)> {};
  struct NUM : terminal<some(cr<"0-9">)> {};
  struct RAW : terminal<!(lit<"["> + ref<NUM> + lit<":]">)+lit<"["> +
                        some(cr<"0-9:">)> {};
  struct Root : rule<create<Doc>(
                    many(append<&Doc::items>(ref<NAME> | ref<BANG>)) |
                    (ref<KEY> + lit<":"> + ref<NAME>) |
                    (lit<"!"> + ((ref<BREAK> + ref<NAME>) | lit<":">)) |
                    (ref<HEAD> + (lit<"::="> | lit<"=">)+ref<NAME>) |
                    (lit<"$"> + ((ref<GET> + ref<NAME> + lit<"{">) |
                                 (ref<NAME> + ref<NAME> + lit<";">))) |
                    (lit<"["> + ref<NUM> + lit<":"> + lit<"]">) |
                    (ref<RAW> + lit<";">) | (lit<"@"> + kw<"if"> + ref<Tail>) |
                    (lit<"#"> + kw<"if"> + ref<Greek>))> {};
  using entry = Root;
  using ignored = list<WS, TAB, TABBED>;
};

}  // namespace tlexguards
