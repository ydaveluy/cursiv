#pragma once

#include "cursiv/grammar/GrammarSpec.hpp"
#include "cursiv/syntax-tree/AstNode.hpp"
namespace trecursive {

struct Node : cursiv::Extends<cursiv::AstNode> {
  string_view text;
  vector<string_view> parts;
};

struct Capture {};

struct InnerLanguage : cursiv::GrammarSpec {
  struct Group : terminal<lit<"("> + option(ref<Group>) + lit<")">> {};
  struct Root : rule<create<Node>(assign<&Node::text>(ref<Group>))> {};
  using entry = Root;
};

struct Base : cursiv::GrammarSpec {
  struct Comment
      : terminal<lit<"/*"> +
                 many(ref<Comment> | (!lit<"/*"> + !lit<"*/"> + any)) +
                 lit<"*/">> {};
  struct OpenComment
      : terminal<lit<"<*"> +
                 many(ref<OpenComment> | (!lit<"<*"> + !lit<"*>"> + any)) +
                 (lit<"*>"> | eof)> {};

  struct Square;
  static constexpr auto BracketText =
      !lit<"("> + !lit<")"> + !lit<"["> + !lit<"]"> + any;
  struct Round
      : terminal<lit<"("> + many(ref<Square> | BracketText) + lit<")">> {};
  struct Square
      : terminal<lit<"["> + many(ref<Round> | BracketText) + lit<"]">> {};

  struct Quoted : terminal<lit<"\""> + many((lit<"\\"> + any) | cr<R"(^"\\)">) +
                           lit<"\"">> {};
  struct Code : terminal<lit<"{"> +
                         many(ref<Code> | ref<Quoted> |
                              (!lit<"{"> + !lit<"}"> + !lit<"\""> + any)) +
                         lit<"}">> {};

  struct Atom : terminal<lit<"a"> + option(ref<Atom>) + option(lit<"b">)> {};
  struct Continued : terminal<ref<Atom> + lit<"b">> {};
  struct Run : terminal<lit<"n"> + option(ref<Run>)> {};
  struct Filled : terminal<option(ref<Run>) + lit<"q">> {};
  struct Positive : terminal<lit<"@", &ref<Comment>> + some(any)> {};
  struct Negative : terminal<lit<"~", !ref<Comment>> + some(any)> {};
  static constexpr auto Padding = many(cr<" "> | ref<Comment>);
  struct Directive : terminal<lit<"#!"> + !(Padding + lit<"[">)+some(any)> {};
  struct Asserted : terminal<&ref<Code> + ref<Code>> {};
  // Each level checks its inner group, or that no `#` follows it, then reads
  // it.
  struct Checked
      : terminal<lit<"("> + option(&ref<Checked> + ref<Checked>) + lit<")">> {};
  struct Unfollowed
      : terminal<lit<"("> +
                 option(!(ref<Unfollowed> + lit<"#">)+ref<Unfollowed>) +
                 lit<")">> {};
  struct Refused : terminal<!ref<Code> + lit<"b">> {};
  struct Repeated : terminal<many(ref<Code>) + lit<"z">> {};
  struct Some : terminal<some(ref<Code>) + lit<"z">> {};
  struct Exact : terminal<repeat<2>(ref<Code>) + lit<"z">> {};
  // Parts that may read nothing before the first byte: a turn of a repetition,
  // a mark and its echo, the opener of a group.
  struct EmptyTurn
      : terminal<some(option(lit<"a"> + ref<EmptyTurn>)) + lit<"x">> {};
  struct EmptyTurns
      : terminal<repeat<2>(many(ref<Comment>)) + option(lit<"-">) + lit<";">> {
  };
  struct EmptyMark
      : terminal<(mark<Capture>(many(lit<"=">)) + same<Capture> + lit<"x">) |
                 (lit<"b"> + ref<EmptyMark>)> {};
  struct EmptyOpener : terminal<through(mark<Capture>(many(lit<"=">)),
                                        lit<"]"> + same<Capture>) |
                                (lit<"b"> + ref<Code>)> {};
  struct Through : terminal<through(ref<Code>, lit<"!">)> {};
  struct Delimited
      : terminal<through(option(lit<"a">), lit<";">) + option(ref<Delimited>)> {
  };
  struct Marked : terminal<lit<"<"> + mark<Capture>(some(cr<"=">)) + lit<">"> +
                           ref<Code> + same<Capture> + lit<";">> {};
  struct MarkedClass : terminal<lit<"<"> + mark<Capture>(cr<"=-">) + lit<">"> +
                                same<Capture> + lit<";">> {};
  struct MarkedLiteral : terminal<lit<"<"> + mark<Capture>(lit<"#">) +
                                  lit<">"> + same<Capture> + lit<";">> {};
  struct Echo
      : terminal<through(lit<"<"> + mark<Capture>(some(cr<"-">)) + lit<">">,
                         lit<"]"> + same<Capture> + lit<";">) +
                 option(lit<"x"> + ref<Echo>)> {};
  struct PaddedEcho
      : terminal<through(lit<"<"> + mark<Capture>(some(cr<"-">)) + lit<">">,
                         lit<"]"> + many(cr<"-">) + same<Capture> + lit<";">) +
                 option(lit<"x"> + ref<PaddedEcho>)> {};
  struct EmptyPaddedEcho
      : terminal<through(lit<"<"> + mark<Capture>(many(cr<"=">)) + lit<">">,
                         lit<"]"> + many(cr<" ">) + same<Capture> + lit<" ">) +
                 option(lit<"x"> + ref<EmptyPaddedEcho>)> {};
  struct AlternateEcho
      : terminal<(through(lit<"<"> + mark<Capture>(some(cr<"a">)) + lit<":">,
                          lit<"]"> + many(cr<"b">) + same<Capture> + lit<";">) |
                  (through(
                      lit<"("> + mark<Capture>(some(cr<"b">)) + lit<":">,
                      lit<"]"> + many(cr<"a">) + same<Capture> + lit<";">))) +
                 option(lit<"x"> + ref<AlternateEcho>)> {};
  struct Unicode : terminal<lit<"λ"> + option(ref<Unicode>) + lit<"ω">> {};
  struct OnlyGuard : terminal<lit<"("> + option(ref<OnlyGuard>) + lit<")">> {};
  struct GuardOnly : terminal<lit<"#", &ref<OnlyGuard>> + some(any)> {};
  struct DataHead : terminal<lit<"b">> {};
  struct OnlyData : terminal<lit<"("> + option(ref<OnlyData>) + lit<")">> {};
  struct DataProbe : rule<ref<DataHead> + ref<OnlyData>> {};
  struct Bytes : rule<some(any)> {};
  struct Barred : rule<lit<"x"> + option(lit<"{|"> + lit<"x"> + lit<"|}">)> {};

  struct SameDelimiter
      : terminal<lit<"<"> +
                 many(!lit<"<"> + (ref<SameDelimiter> | (!lit<"<"> + any))) +
                 lit<"<">> {};
  static constexpr auto LongClose = lit<"yy"> | lit<"y", !lit<"y">>;
  struct PrefixClose
      : terminal<lit<"x"> +
                 many(!LongClose + (ref<PrefixClose> | (!lit<"x"> + any))) +
                 LongClose> {};
  static constexpr auto RawOpen = lit<"a"> | lit<"ab">;
  static constexpr auto LongOpen = lit<"ab"> | lit<"a", !lit<"b">>;
  struct InnerGroup;
  static constexpr auto GroupItem =
      !lit<"b"> + (ref<InnerGroup> | (!RawOpen + any));
  struct InnerGroup : terminal<LongOpen + many(GroupItem) + lit<"b">> {};
  struct OuterGroup : terminal<RawOpen + many(GroupItem) + lit<"b">> {};

  static constexpr auto MultiOpen = lit<"{|"> | lit<"(|">;
  static constexpr auto MultiClose = lit<"|}"> | lit<"|)">;
  struct Multi : terminal<MultiOpen +
                          many(ref<Multi> | (!MultiOpen + !MultiClose + any)) +
                          MultiClose> {};

  template <class T>
  static constexpr auto Read = assign<&Node::text>(ref<T>);
  struct Root
      : rule<create<Node>(
            ((lit<"comment:"> + Read<Comment> + lit<"!">) |
             (lit<"pair:"> + append<&Node::parts>(ref<Comment>) + lit<"x"> +
              append<&Node::parts>(ref<Comment>)) |
             (lit<"open:"> + Read<OpenComment>) |
             (lit<"mutual:"> + Read<Round> + lit<"!">) |
             (lit<"code:"> + Read<Code> + lit<"!">) |
             (lit<"barred:"> + Read<Barred> + lit<"!">) |
             (lit<"barcode:"> + Read<Barred> + append<&Node::parts>(ref<Code>) +
              lit<"!">) |
             (lit<"continuation:"> + Read<Continued> + lit<"!">) |
             (lit<"optional:"> + Read<Filled> + lit<"!">) |
             (lit<"directive:"> +
              (Read<Directive> | (lit<"#"> + lit<"!"> + Padding + lit<"[">))) |
             (lit<"asserted:"> + Read<Asserted> + lit<"!">) |
             (lit<"checked:"> + Read<Checked> + lit<"!">) |
             (lit<"unfollowed:"> + Read<Unfollowed> + lit<"!">) |
             (lit<"refused:"> + Read<Refused> + lit<"!">) |
             (lit<"many:"> + Read<Repeated> + lit<"!">) |
             (lit<"some:"> + Read<Some> + lit<"!">) |
             (lit<"exact:"> + Read<Exact> + lit<"!">) |
             (lit<"emptyturn:"> + Read<EmptyTurn> + lit<"!">) |
             (lit<"emptyturns:"> + Read<EmptyTurns> + lit<"!">) |
             (lit<"emptymark:"> + Read<EmptyMark> + lit<"!">) |
             (lit<"emptyopener:"> + Read<EmptyOpener> + lit<"!">) |
             (lit<"through:"> + Read<Through>) |
             (lit<"emptyopen:"> + Read<Delimited>) |
             (lit<"marked:"> + Read<Marked>) | (lit<"echo:"> + Read<Echo>) |
             (lit<"markclass:"> + Read<MarkedClass>) |
             (lit<"marklit:"> + Read<MarkedLiteral>) |
             (lit<"paddecho:"> + Read<PaddedEcho>) |
             (lit<"emptyecho:"> + Read<EmptyPaddedEcho>) |
             (lit<"altecho:"> + Read<AlternateEcho>) |
             (lit<"unicode:"> + Read<Unicode> + lit<"!">) |
             (lit<"guardonly:"> + Read<GuardOnly>) |
             (lit<"dataonly:"> + &ref<DataProbe> + Read<Bytes>) |
             (lit<"same:"> + Read<SameDelimiter> + lit<"!">) |
             (lit<"longclose:"> + Read<PrefixClose> + lit<"y!">) |
             (lit<"shortclose:"> + Read<PrefixClose> + lit<"yy!">) |
             (lit<"opener:"> + Read<OuterGroup> + lit<"!">) |
             (lit<"multi:"> + Read<Multi> + lit<"!">) |
             (lit<"positive:"> + Read<Positive>) |
             (lit<"negative:"> + Read<Negative>)) +
            eof)> {};
  using entry = Root;
};

}  // namespace trecursive

namespace trightlinear {
struct Node : cursiv::Extends<cursiv::AstNode> {
  string_view text;
};
struct Capture {};
struct Outer {};

struct Base : cursiv::GrammarSpec {
  struct Run : terminal<lit<"a"> + option(ref<Run>)> {};
  struct Sequence : terminal<lit<"a"> + lit<"b"> + option(ref<Sequence>)> {};
  struct Ambiguous : terminal<(lit<"a"> | lit<"ab">)+option(ref<Ambiguous>)> {};
  struct Alternative : terminal<lit<"c"> | (lit<"c"> + ref<Alternative>)> {};
  struct Reversed : terminal<(lit<"d"> + ref<Reversed>) | lit<"d">> {};
  struct SequenceAlternative
      : terminal<(lit<"a"> + lit<"b">) |
                 (lit<"a"> + lit<"b"> + ref<SequenceAlternative>)> {};
  struct Unicode : terminal<(lit<"λ"> | lit<"😀">)+option(ref<Unicode>)> {};
  struct Counted : terminal<repeat<1, 3>(lit<"e">) + option(ref<Counted>)> {};
  struct Variable
      : terminal<some(lit<"x">) + lit<"y"> + option(ref<Variable>)> {};
  struct BigCount : terminal<repeat<100000>(lit<"z">) + option(ref<BigCount>)> {
  };
  // Terminals named again among their own arms read what their other arms read.
  struct Ping;
  struct Pong : terminal<lit<"o"> | (!lit<"x"> + ref<Ping>)> {};
  struct Ping : terminal<lit<"i"> | ref<Pong>> {};

  // A shorter endpoint of the callee is needed for the caller's suffix.
  struct Suffix : terminal<ref<Run> + lit<"a"> + lit<"!">> {};
  struct AmbiguousSuffix : terminal<ref<Ambiguous> + lit<"b"> + lit<"!">> {};
  struct Wrapped
      : terminal<mark<Outer>(repeat<1>(lit<"#">)) + ref<Run> + same<Outer>> {};

  // These bodies must keep their call semantics. Each invocation marks its
  // own run, and the call below it starts with none.
  struct Marked
      : terminal<mark<Capture>(repeat<1>(lit<"m">)) +
                 option(lit<"s"> + same<Capture>) + option(ref<Marked>)> {};
  struct Guarded : terminal<lit<"g", !lit<"x">> + option(ref<Guarded>)> {};
  struct EndGuarded : terminal<lit<"q", eof> + option(ref<EndGuarded>)> {};
  struct Nested : terminal<lit<"("> + option(ref<Nested>) + lit<")">> {};
  // A keyword and another literal, each with a test only the matcher reads:
  // the matcher reads every branch.
  struct Tagged : terminal<(kw<"tag"> + &(lit<":"> + ref<Nested>)) |
                           (lit<"tag"> + &(lit<";"> + ref<Nested>))> {};
  // A keyword and other literals only the matcher reads: the keyword is a
  // prefix of one and reads the same text as the other.
  struct Banged
      : terminal<(kw<"b"> + !ref<Nested>) | (lit<"b!"> + !ref<Nested>) |
                 (lit<"b"> + !ref<Nested>)> {};
  // Another literal, and a keyword read only through a cycle of two calls,
  // beside a word that reads the same text.
  struct Switch;
  struct Switched : terminal<lit<"on"> | (!lit<"x"> + ref<Switch>)> {};
  struct Switch : terminal<kw<"off"> | (!lit<"y"> + ref<Switched>)> {};
  struct Word : terminal<some(cr<"a-z">)> {};
  // A cycle of levels, each naming the next behind any of four tests: a
  // level's first bytes are built once, not once per path to it.
  template <class T>
  static constexpr auto Next = (!lit<"w"> + ref<T>) | (!lit<"x"> + ref<T>) |
                               (!lit<"y"> + ref<T>) | (!lit<"z"> + ref<T>);
  struct Level0;
  struct Level7 : terminal<kw<"k7"> | lit<"l7"> | Next<Level0>> {};
  struct Level6 : terminal<kw<"k6"> | lit<"l6"> | Next<Level7>> {};
  struct Level5 : terminal<kw<"k5"> | lit<"l5"> | Next<Level6>> {};
  struct Level4 : terminal<kw<"k4"> | lit<"l4"> | Next<Level5>> {};
  struct Level3 : terminal<kw<"k3"> | lit<"l3"> | Next<Level4>> {};
  struct Level2 : terminal<kw<"k2"> | lit<"l2"> | Next<Level3>> {};
  struct Level1 : terminal<kw<"k1"> | lit<"l1"> | Next<Level2>> {};
  struct Level0 : terminal<kw<"k0"> | lit<"l0"> | Next<Level1>> {};
  // Each call ends at every second place of a run of `a`.
  struct Odd : terminal<lit<"a"> + option(ref<Odd> + lit<"a">)> {};
  // A group whose text may hold its delimiters: it ends at every `$`.
  struct Loose : terminal<lit<"^"> + many(ref<Loose> | any) + lit<"$">> {};
  // Each end of the capture reads the rest of the text again.
  struct Recaptured : terminal<mark<Capture>(many(cr<"ab">)) + many(lit<"ab">) +
                               lit<"z"> + same<Capture>> {};
  // Two terminals on a cycle, each naming the other behind any of three tests,
  // beside keywords and a nest only the matcher reads.
  template <class T>
  static constexpr auto Round =
      (!lit<"q"> + ref<T>) | (!lit<"r"> + ref<T>) | (!lit<"s"> + ref<T>);
  struct Ringed;
  struct Ring : terminal<kw<"ra"> | ref<Nested> | Round<Ringed>> {};
  struct Ringed : terminal<kw<"rb"> | Round<Ring>> {};
  // A condition that asks for a terminal where it is being read does not hold
  // there: its other arms read it, or nothing does.
  struct SelfAsked : terminal<kw<"on"> | (&ref<SelfAsked> + lit<"a">)> {};
  struct SelfRead : terminal<kw<"on"> | (&ref<SelfRead> + ref<SelfRead>)> {};
  struct Led : terminal<(&ref<Led> + ref<Run> + lit<"b">) | ref<Run>> {};
  // Conditions that ask for each other: what one taken not to hold finds is
  // not kept for the reads that follow.
  struct Asking;
  struct Asked : terminal<(&(ref<Asking> + any) + ref<Nested> + lit<"q">) |
                          ref<Nested>> {};
  struct Asking : terminal<&ref<Asked> + any> {};
  struct AskedLater : terminal<&ref<Asking> + ref<Asked>> {};
  struct TornAny;
  struct TornBang;
  struct Torn
      : terminal<(!ref<TornAny> + lit<"a">) | (&ref<TornBang> + lit<"a">) |
                 (lit<"("> + ref<Torn> + lit<")">)> {};
  struct TornAny : terminal<ref<Torn> + any> {};
  struct TornBang : terminal<ref<Torn> + cr<"!">> {};
  struct TornEnd : terminal<ref<Torn> + lit<"!">> {};
  struct TornEnds : terminal<ref<Torn> + lit<"!"> + option(lit<"?">)> {};
  struct SwappedAny;
  struct SwappedBang;
  struct Swapped : terminal<(&ref<SwappedBang> + lit<"a">) |
                            (!ref<SwappedAny> + lit<"a">) |
                            (lit<"("> + ref<Swapped> + lit<")">)> {};
  struct SwappedAny : terminal<ref<Swapped> + any> {};
  struct SwappedBang : terminal<ref<Swapped> + cr<"!">> {};
  struct SwappedEnd : terminal<ref<Swapped> + lit<"!">> {};
  // A call that asks a condition again inside its search takes it not to hold:
  // what the call's callers find there is not kept for the reads that follow.
  struct Held;
  struct HeldShy : terminal<(!ref<Held> + lit<"ab">) | lit<"a">> {};
  struct HeldPair : terminal<ref<HeldShy> + cr<"bc">> {};
  struct Held : terminal<ref<HeldPair> + lit<"c">> {};
  struct HeldAfter
      : terminal<&ref<Held> + !(ref<HeldPair> + lit<"!">)+some(any)> {};
  // Nests whose levels ask for themselves, where they stand or before: each
  // level keeps what the levels it reads find.
  struct Paired
      : terminal<lit<"("> + option(&ref<Paired> + ref<Paired>) + lit<")">> {};
  struct SelfNested
      : terminal<(&ref<SelfNested> + lit<"s"> + ref<Paired> + lit<"z">) |
                 (lit<"s"> + ref<Paired>)> {};
  struct Opened;
  struct Opening
      : terminal<lit<"("> + option(ref<Opened> | ref<Opening>) + lit<")">> {};
  struct Opened : terminal<(&ref<Opened> + lit<"("> + lit<"z">) |
                           (ref<Opening> + lit<"!">)> {};
  struct SelfLevels
      : terminal<(&ref<SelfLevels> + lit<"("> + lit<"x">) |
                 (lit<"("> + option(ref<SelfLevels>) + lit<")">)> {};
  // A condition that asks for its terminal where it stands and reads on to the
  // end: what it reads past that place is kept.
  struct Halt : terminal<lit<"!"> | (lit<"("> + ref<Halt> + lit<")">)> {};
  struct Onward;
  struct Lead : terminal<(!ref<Onward> + lit<"a">) |
                         (lit<"("> + ref<Lead> + lit<")">)> {};
  struct Onward : terminal<(ref<Lead> + lit<"x">) |
                           (lit<"a"> + lit<"b"> + many(lit<"ab">) + !ref<Halt> +
                            lit<"!">)> {};
  struct Pairs : terminal<some(ref<Lead> + lit<"b">) + lit<"!">> {};

  template <class T>
  static constexpr auto Read = assign<&Node::text>(ref<T>);
  struct Root
      : rule<create<Node>(
            (lit<"run:"> + Read<Run>) | (lit<"sequence:"> + Read<Sequence>) |
            (lit<"ambiguous:"> + Read<Ambiguous>) |
            (lit<"alternative:"> + Read<Alternative>) |
            (lit<"reversed:"> + Read<Reversed>) |
            (lit<"seqalt:"> + Read<SequenceAlternative>) |
            (lit<"unicode:"> + Read<Unicode>) |
            (lit<"counted:"> + Read<Counted>) |
            (lit<"variable:"> + Read<Variable>) |
            (lit<"bigcount:"> + Read<BigCount>) | (lit<"ping:"> + Read<Ping>) |
            (lit<"tagged:"> + Read<Tagged> +
             (lit<":"> | lit<";">)+ref<Nested>) |
            (lit<"banged:"> + Read<Banged> + lit<";">) |
            (lit<"switched:"> + (ref<Word> | Read<Switched>)+lit<";">) |
            (lit<"level:"> + Read<Level0>) | (lit<"suffix:"> + Read<Suffix>) |
            (lit<"ambsuffix:"> + Read<AmbiguousSuffix>) |
            (lit<"wrapped:"> + Read<Wrapped>) |
            (lit<"marked:"> + Read<Marked>) |
            (lit<"guarded:"> + Read<Guarded>) |
            (lit<"end:"> + Read<EndGuarded>) | (lit<"nested:"> + Read<Nested>) |
            (lit<"odd:"> + Read<Odd>) | (lit<"loose:"> + Read<Loose>) |
            (lit<"recapture:"> + Read<Recaptured>) |
            (lit<"ring:"> + Read<Ring>) |
            (lit<"selfasked:"> + Read<SelfAsked>) |
            (lit<"selfread:"> + Read<SelfRead>) | (lit<"led:"> + Read<Led>) |
            (lit<"asked:"> + Read<AskedLater>) |
            (lit<"selfnested:"> + Read<SelfNested>) |
            (lit<"opening:"> + Read<Opening>) |
            (lit<"selflevels:"> + Read<SelfLevels>) |
            (lit<"pairs:"> + Read<Pairs>) |
            (lit<"torn:"> + (Read<TornEnd> | Read<TornEnds>)) |
            (lit<"tornends:"> + Read<TornEnds>) |
            (lit<"swapped:"> + Read<SwappedEnd>) |
            (lit<"held:"> + Read<HeldAfter>))> {};
  using entry = Root;
};
}  // namespace trightlinear

namespace trecursive {
struct Suite : Base {
  struct Entry : rule<ref<Base::Root> | ref<InnerLanguage::Root> |
                      (lit<"rightlinear:"> + ref<trightlinear::Base::Root>)> {};
  using entry = Entry;
};
}  // namespace trecursive
