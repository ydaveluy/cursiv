#include "cursiv/engine/lexer/LexAutomaton.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "cursiv/Check.hpp"
#include "cursiv/engine/grammar/GrammarImage.hpp"
#include "cursiv/engine/grammar/Refused.hpp"
#include "cursiv/engine/parser/Tables.hpp"
#include "cursiv/grammar/GrammarSpec.hpp"
#include "support/Stages.hpp"

namespace {

using namespace cursiv::engine::gen;
using support::stages::lexer_of;
using support::stages::lowered;
using support::stages::Postfix;
using support::stages::refused;

struct SharedMarks : cursiv::GrammarSpec {
  struct Tag {};
  static constexpr auto markTag = mark<Tag>(lit<"#">);
  static constexpr auto first = &(lit<"a"> + &same<Tag>);
  static constexpr auto second = &(lit<"b"> + &same<Tag>);

  template <auto Arms>
  struct Grammar : cursiv::GrammarSpec {
    struct Token : terminal<Arms + some(any)> {};
    struct Root : rule<ref<Token>> {};
    using entry = Root;
  };
};

template <auto Arms>
bool shared_capture_is_defined() {
  using G = SharedMarks::Grammar<Arms>;
  auto [image, cfg] = lowered<G>();
  LexAutomatonBuilder lexer(image);
  try {
    for (std::uint16_t t = 1; t < cfg.terminals.size(); ++t)
      lexer.add(t, cfg.terminals[t]);
    return true;
  } catch (const Refused& error) {
    CHECK(std::string_view(error.what()).find("not set on every path") !=
          std::string_view::npos);
    return false;
  }
}

void a_capture_is_set_on_every_path() {
  using M = SharedMarks;
  constexpr auto first = M::markTag + M::first;
  constexpr auto second = M::markTag + M::second;
  constexpr auto missing = M::lit<"!"> + M::second;
  CHECK((shared_capture_is_defined<first | second>()));
  CHECK((!shared_capture_is_defined<first | missing>()));
  CHECK((!shared_capture_is_defined<missing | first>()));
  CHECK((!shared_capture_is_defined<M::same<M::Tag>>()));
}

void the_lexer_distinguishes_all_256_bytes() {
  GrammarImage image;
  LexAutomatonBuilder lexer(image);
  std::array<char, 256> bytes;
  for (unsigned b = 0; b < bytes.size(); ++b) {
    bytes[b] = static_cast<char>(b);
    Terminal token;
    token.body = static_cast<ImageId>(image.nodes.size());
    auto& node = image.nodes.emplace_back();
    node.kind = ImageKind::lit;
    node.text = {&bytes[b], 1};
    lexer.add(static_cast<std::uint16_t>(b + 1), token);
  }
  const auto dfa = std::move(lexer).build(bytes.size() + 1);
  CHECK(dfa.nclasses == bytes.size());
  for (unsigned b = 0; b < bytes.size(); ++b) {
    const auto& ends = dfa.endings(dfa.next[dfa.nclasses + dfa.classOf[b]]);
    CHECK(ends.size() == 1 && ends.front().term == b + 1);
  }
}

// A line whose class holds every character past ASCII, or all but one.
template <auto Class>
struct LineComment : cursiv::GrammarSpec {
  struct NOTE : terminal<lit<"#"> + many(Class)> {};
  struct Root : rule<ref<NOTE>> {};
  using entry = Root;
};

// The ends told after `#` and each prefix of `bytes`: `x` for an end that waits
// for nothing, `?` for one that needs the end of the input, `-` for none.
template <auto Class>
std::string ends_inside(std::string_view bytes) {
  auto [image, cfg] = lowered<LineComment<Class>>();
  const auto dfa = lexer_of(image, cfg);
  std::uint32_t at = dfa.next[dfa.nclasses + dfa.classOf['#']];
  std::string told;
  for (const char c : bytes) {
    at = dfa.next[at * dfa.nclasses +
                  dfa.classOf[static_cast<unsigned char>(c)]];
    const auto& ends = dfa.endings(at);
    told += ends.empty()                                          ? '-'
            : ends.front().guard == cursiv::engine::LexTest::none ? 'x'
                                                                  : '?';
  }
  return told;
}

void an_end_inside_a_character_waits_only_where_the_character_ends_the_token() {
  using G = cursiv::GrammarSpec;
  constexpr auto line = G::cr<"^\r\n">;
  constexpr auto butOne = G::cr<"^\r\n\u00e9">;
  CHECK(ends_inside<line>("\xC3\xA9\xE2\x82\xAC!") == "xxxxxx");
  CHECK(ends_inside<butOne>("\xC3\xA8!") == "?xx");
  CHECK(ends_inside<butOne>("\xC3!") == "?x");
  CHECK(ends_inside<butOne>("\xC3\xA9") == "?-");
}

// Texts that each stop at some characters past ASCII.
struct UnlikeTexts : cursiv::GrammarSpec {
  struct NoLetter : terminal<some(~uc::L)> {};
  struct NoDigit : terminal<some(~uc::N)> {};
  struct NoSign : terminal<some(~uc::P)> {};
  struct Line : terminal<some(cr<"^\n">)> {};
  struct Root : rule<ref<NoLetter> | ref<NoDigit> | ref<NoSign> | ref<Line>> {};
  using entry = Root;
};

// The ends inside a character wait together or not at all.
void texts_that_stop_at_other_characters_share_their_states() {
  auto [image, cfg] = lowered<UnlikeTexts>();
  CHECK(lexer_of(image, cfg).nstates() < 6000);
}

struct OverlappingRuns : cursiv::GrammarSpec {
  struct WS : terminal<some(lit<" "> | lit<"a!">)> {};
  using ignored = WS;
  struct X : terminal<some(lit<"ax"> | lit<"bx">)> {};
  struct Y : terminal<some(lit<"ay"> | lit<"by">)> {};
  struct Z : terminal<some(lit<"cz"> | lit<"dz">)> {};
  struct Root : rule<create<Postfix>(ref<X> | ref<Z> | ref<Y>)> {};
  using entry = Root;
};

// The names of the tokens that may end after `text`, each with a `*` where the
// matcher reads it.
std::string ends_after(const Cfg& cfg, const LexDfa& dfa,
                       std::string_view text) {
  std::uint32_t at = 1;
  for (const char c : text)
    at = dfa.next[at * dfa.nclasses +
                  dfa.classOf[static_cast<unsigned char>(c)]];
  std::set<std::string> names;
  for (const auto& a : dfa.endings(at))
    names.insert(cfg.terminals[a.term].name +
                 (a.guard == cursiv::engine::LexTest::match ? "*" : ""));
  std::string told;
  for (const auto& name : names) told += (told.empty() ? "" : " ") + name;
  return told;
}

void overlapping_runs_are_read_side_by_side(bool reversed) {
  auto [image, cfg] = lowered<OverlappingRuns>();
  LexAutomatonBuilder lexer(image);
  for (std::uint16_t i = 1; i < cfg.terminals.size(); ++i) {
    const auto t =
        static_cast<std::uint16_t>(reversed ? cfg.terminals.size() - i : i);
    lexer.add(t, cfg.terminals[t]);
  }
  const auto dfa = std::move(lexer).build(cfg.terminals.size());
  CHECK(ends_after(cfg, dfa, "a").empty());
  CHECK(ends_after(cfg, dfa, "ax") == "X");
  CHECK(ends_after(cfg, dfa, "axbx") == "X");
  CHECK(ends_after(cfg, dfa, "ay") == "Y");
  CHECK(ends_after(cfg, dfa, "a!") == "WS");
  CHECK(ends_after(cfg, dfa, "czdz") == "Z");
}

// Repetitions whose lengths meet only after their product.
struct UnevenRuns : cursiv::GrammarSpec {
  struct WS : terminal<some(lit<" "> | lit<"\t">)> {};
  using ignored = WS;
  template <std::size_t N>
  static constexpr auto Of = some(lit<"b"> | repeat<N>(cr<"a">));
  struct Seven : terminal<Of<7>> {};
  struct Eleven : terminal<Of<11>> {};
  struct Thirteen : terminal<Of<13>> {};
  struct Name
      : terminal<some(cr<"c-z"> | (lit<"-"> + !(many(lit<" ">) + lit<">">)))> {
  };
  struct Root : rule<create<Postfix>(ref<Seven> | ref<Eleven> | ref<Thirteen> |
                                     ref<Name>)> {};
  using entry = Root;
};

void runs_that_meet_in_too_many_ways_are_read_by_the_matcher() {
  auto [image, cfg] = lowered<UnevenRuns>();
  const auto dfa = lexer_of(image, cfg);
  CHECK(dfa.nstates() < 20);
  CHECK(ends_after(cfg, dfa, "a") == "Eleven* Seven* Thirteen*");
  CHECK(ends_after(cfg, dfa, " \t") == "WS");
  // Its conditions are exits there: no end waits for one.
  CHECK(ends_after(cfg, dfa, "c") == "Name*");
  for (const auto& set : dfa.matcher.acceptSets)
    for (const auto& a : set) CHECK(a.guard != cursiv::engine::LexTest::ahead);
}

// Repetitions whose product and the text a test looks through are both small.
struct SmallRuns : cursiv::GrammarSpec {
  template <std::size_t N>
  static constexpr auto Of = some(lit<"b"> | repeat<N>(lit<"a">));
  struct Five : terminal<Of<5>> {};
  struct Nine : terminal<Of<9>> {};
  struct Hash : terminal<lit<"#"> + !(repeat<60>(lit<"x">) + lit<"y">)> {};
  struct Root : rule<create<Postfix>(ref<Five> | ref<Nine> | ref<Hash>)> {};
  using entry = Root;
};

void small_runs_are_read_by_the_automaton() {
  auto [image, cfg] = lowered<SmallRuns>();
  const auto dfa = lexer_of(image, cfg);
  for (const bool matched : dfa.matcher.matched) CHECK(!matched);
}

// Lines told by a letter further on in them.
template <std::size_t N>
struct MarkedLines : cursiv::GrammarSpec {
  template <std::size_t I>
  static constexpr auto letter = [] {
    const char name[] = {static_cast<char>('A' + I), '\0'};
    return cursiv::str(name);
  }();
  template <std::size_t I>
  struct Line : terminal<lit<"#"> +
                         &(many(cr<"^\n">) + lit<letter<I>>)+some(cr<"^\n">)> {
  };
  template <std::size_t... I>
  static constexpr auto lines(std::index_sequence<I...>) {
    return (ref<Line<I>> | ...);
  }
  struct Root : rule<create<Postfix>(lines(std::make_index_sequence<N>{}))> {};
  using entry = Root;
};

template <std::size_t N>
std::size_t marked_line_states() {
  auto [image, cfg] = lowered<MarkedLines<N>>();
  const auto dfa = lexer_of(image, cfg);
  return dfa.nstates() + dfa.matcher.nstates();
}

void conditions_that_read_far_add_their_states() {
  const auto six = marked_line_states<6>(), twelve = marked_line_states<12>();
  if (twelve > 4 * six)
    std::printf("6 marked lines have %zu states, 12 have %zu\n", six, twelve);
  CHECK(twelve <= 4 * six);
}

struct SignedNumbers : cursiv::GrammarSpec {
  struct Word : terminal<some(cr<"a-z">) + many(lit<"-"> + some(cr<"0-9">))> {};
  struct Root : rule<create<Postfix>(ref<Word>)> {};
  using entry = Root;
};

// A repetition left out leads past its item, not into the loop that ends it.
void a_repetition_starts_with_its_item() {
  auto [image, cfg] = lowered<SignedNumbers>();
  const auto dfa = lexer_of(image, cfg);
  const auto ends = [&](std::string_view text) {
    std::uint32_t state = 1;
    for (const char c : text)
      state = dfa.next[state * dfa.nclasses +
                       dfa.classOf[static_cast<unsigned char>(c)]];
    return !dfa.endings(state).empty();
  };
  CHECK(ends("a") && ends("ab-1") && ends("a-12-3"));
  CHECK(!ends("a1") && !ends("a-") && !ends("a-1-"));
}

// A name that is no number and no capitalised word: its condition reads on
// without bound, and its ends wait on it in several ways.
struct UnboundedCondition : cursiv::GrammarSpec {
  static constexpr auto NameChar = cr<"^ ,">;
  struct WS : terminal<some(lit<" ">)> {};
  using ignored = WS;
  struct Name
      : terminal<!((some(d) | (cr<"A-Z"> + many(cr<"a-z">))) + !NameChar) +
                 some(NameChar)> {};
  struct Root : rule<create<Postfix>(some(ref<Name>))> {};
  using entry = Root;
};

void an_unbounded_condition_is_read_beside_its_token() {
  auto [image, cfg] = lowered<UnboundedCondition>();
  const auto dfa = lexer_of(image, cfg);
  for (const std::string_view text : {"a", "ab", "1a", "ABc", "Ab1"})
    CHECK(ends_after(cfg, dfa, text) == "Name");
  for (const std::string_view text : {"1", "12", "A", "Ab"})
    CHECK(ends_after(cfg, dfa, text).empty());
  CHECK(ends_after(cfg, dfa, " ") == "WS");
}

// A keyword whose condition reads past it, beside one that asks nothing.
struct TestedKeyword : cursiv::GrammarSpec {
  struct Mark : terminal<(!(kw<"end"> + lit<"!">)+kw<"end">) | kw<"stop">> {};
  struct Root : rule<create<Postfix>(ref<Mark>)> {};
  using entry = Root;
};

void a_keyword_reads_on_only_for_its_own_condition() {
  auto [image, cfg] = lowered<TestedKeyword>();
  const auto dfa = lexer_of(image, cfg);
  CHECK(ends_after(cfg, dfa, "end ") == "Mark");
  CHECK(ends_after(cfg, dfa, "end!").empty());
  CHECK(ends_after(cfg, dfa, "ends").empty());
  CHECK(ends_after(cfg, dfa, "stop") == "Mark");
  CHECK(ends_after(cfg, dfa, "stop ").empty());
}

// A chain of terminals, each reading the one before, and a terminal that
// reads any of them: each call is followed to the literal once, so the lexer
// is built in time linear in the chain, well within the bound.
void a_chain_of_terminal_calls_is_followed_once() {
  constexpr std::size_t kLinks = 8000;
  const ImageDesc letter{.kind = ImageKind::lit, .text = "a"};
  std::vector<ImageStageDesc> stages(kLinks);
  std::vector<ImageRuleDesc> rules(kLinks);
  std::vector<ImageDesc> calls(kLinks), docs(kLinks);
  std::vector<const ImageDesc*> arms(kLinks);
  for (std::size_t k = 0; k < kLinks; ++k) {
    stages[k].body = k == 0 ? &letter : &docs[k - 1];
    rules[k] = {.name = "Link", .stage = &stages[k]};
    calls[k] = {.kind = ImageKind::ref, .rule = &rules[k]};
    arms[k] = &calls[k];
    docs[k] = {.kind = ImageKind::doc, .children = {&arms[k], 1}};
  }
  const ImageDesc any{.kind = ImageKind::choice, .children = arms};
  const auto start = std::chrono::steady_clock::now();
  GrammarImage image;
  Terminal terminal;
  terminal.name = "Any";
  terminal.body = image.node(any);
  CHECK(image.bare(image.node(docs.back())) == image.node(letter));
  LexAutomatonBuilder lexer(image);
  lexer.add(1, terminal);
  (void)std::move(lexer).build(2);
  const auto spent = std::chrono::steady_clock::now() - start;
  if (spent >= std::chrono::seconds(1))
    std::printf("a chain of %zu terminal calls took %lld ms\n", kLinks,
                static_cast<long long>(
                    std::chrono::duration_cast<std::chrono::milliseconds>(spent)
                        .count()));
  CHECK(spent < std::chrono::seconds(1));
}

// Two terminals on a cycle, each reaching the other by `K` tested arms, beside
// keywords and a nest only the matcher reads.
template <std::size_t K>
struct TestedRing : cursiv::GrammarSpec {
  struct Nest : terminal<lit<"("> + option(ref<Nest>) + lit<")">> {};
  template <class To>
  static constexpr auto arms = []<std::size_t... I>(std::index_sequence<I...>) {
    return ((!repeat<I + 1>(lit<"q">) + ref<To>) | ...);
  }(std::make_index_sequence<K>{});
  struct Second;
  struct First : terminal<kw<"ka"> | ref<Nest> | arms<Second>> {};
  struct Second : terminal<kw<"kb"> | arms<First>> {};
  struct Root : rule<create<Postfix>(ref<First>)> {};
  using entry = Root;
};

// A ring of `M` terminals, each a token of its own that names the next behind
// one test, beside a keyword and a nest only the matcher reads.
template <std::size_t M>
struct LinkedRing : cursiv::GrammarSpec {
  struct Nest : terminal<lit<"("> + option(ref<Nest>) + lit<")">> {};
  template <std::size_t I>
  struct Link
      : terminal<kw<"k"> | ref<Nest> | (!lit<"q"> + ref<Link<(I + 1) % M>>)> {};
  static constexpr auto links =
      []<std::size_t... I>(std::index_sequence<I...>) {
        return ((repeat<I + 1>(lit<"p">) + ref<Link<I>>) | ...);
      }(std::make_index_sequence<M>{});
  struct Root : rule<create<Postfix>(links)> {};
  using entry = Root;
};

// The matcher's exits for grammar `G`.
template <class G>
std::size_t ring_exits() {
  auto [image, cfg] = lowered<G>();
  return lexer_of(image, cfg).matcher.exits.size();
}

void a_cycle_of_terminals_is_read_once() {
  // The matcher calls a choice of the cycle where it meets it, and the tokens
  // of a ring share its cycle: twice the arms or the tokens add twice the
  // exits, not the paths round the cycle.
  const auto small = ring_exits<TestedRing<6>>(),
             ring = ring_exits<TestedRing<12>>(),
             wider = ring_exits<TestedRing<24>>();
  if (wider - ring > 2 * (ring - small))
    std::printf("a ring of 6 arms has %zu exits, of 12 arms %zu, of 24 %zu\n",
                small, ring, wider);
  CHECK(wider - ring <= 2 * (ring - small));
  const auto linked = ring_exits<LinkedRing<8>>(),
             longer = ring_exits<LinkedRing<16>>();
  if (longer > 2 * linked)
    std::printf("a ring of 8 tokens has %zu exits, of 16 tokens %zu\n", linked,
                longer);
  CHECK(longer <= 2 * linked);
}

struct NamedClosers : cursiv::GrammarSpec {
  struct Close : terminal<lit<"*/">> {};
  template <auto Closer>
  struct Grammar : cursiv::GrammarSpec {
    struct Comment : terminal<through(lit<"/*">, Closer)> {};
    struct Root : rule<create<Postfix>(ref<Comment> | ref<Close>)> {};
    using entry = Root;
  };
};

// The lexer's table where a comment closes on `Closer`.
template <auto Closer>
std::vector<std::uint16_t> closing_table() {
  using G = NamedClosers::Grammar<Closer>;
  auto [image, cfg] = lowered<G>();
  return lexer_of(image, cfg).next;
}

void a_closer_reads_as_its_literal() {
  using N = NamedClosers;
  // A closer behind a doc or a terminal's name is read as its literal is.
  CHECK(closing_table<N::lit<"*/">.doc<"Ends the comment.">()>() ==
        closing_table<N::lit<"*/">>());
  CHECK(closing_table<N::ref<N::Close>>() == closing_table<N::lit<"*/">>());
}

// Terminals, classes and gaps the lexer has no automaton for.
struct Unread : cursiv::GrammarSpec {
  struct WS : terminal<some(s)> {};
  struct Loop : terminal<!lit<"x"> + ref<Loop>> {};
  struct Left : terminal<ref<Left> + lit<"a">> {};
  struct Glued : terminal<lit<"a"> + gap::none + lit<"b">> {};
  template <int>
  struct Tag {};
  template <int... Tags>
  struct Marked : terminal<(mark<Tag<Tags>>(lit<"a">) + ...) + same<Tag<0>>> {};
  struct MarkedRun
      : terminal<repeat<100>(mark<Tag<0>>(lit<"a">)) + same<Tag<0>>> {};
  struct Never : terminal<lit<"a"> + cr<"">> {};
  static constexpr auto Echoed = mark<Tag<0>>(many(lit<"a">)) + same<Tag<0>>;
  struct OnlyEcho : terminal<Echoed> {};
  struct EchoFirst : terminal<Echoed + lit<"b">> {};
  struct OnlyTurns : terminal<some(option(lit<"a"> + ref<OnlyTurns>))> {};
  struct TurnsFirst
      : terminal<some(option(lit<"a"> + ref<TurnsFirst>)) + lit<"b">> {};
  struct OpenFirst
      : terminal<through(option(lit<"a">), lit<"]"> + option(ref<OpenFirst>))> {
  };
  struct Empty : rule<ref<Never>> {};
  struct Gap
      : rule<lit<"a"> + gap::has(through(lit<"/">, lit<"/">)) + lit<"b">> {};
  struct LongGap : rule<lit<"a"> + gap::has(repeat<100>(s)) + lit<"b">> {};
};

template <class T>
struct UnreadToken : Unread {
  struct Root : rule<lit<"a"> + ref<T>> {};
  using entry = Root;
};

template <class R>
struct UnreadGrammar : Unread {
  using entry = R;
  using ignored = WS;
};

void what_the_lexer_cannot_read_is_refused() {
  CHECK(refused<UnreadToken<Unread::Loop>>(
      "Loop cannot be read (a terminal that only reads itself)"));
  CHECK(refused<UnreadToken<Unread::Left>>(
      "Left cannot be read (a terminal that only reads itself)"));
  CHECK(refused<UnreadToken<Unread::Glued>>(
      "Glued cannot be read (a construct only a rule reads)"));
  CHECK(
      !refused<UnreadToken<Unread::Marked<0, 1, 2, 3>>>("more than four tags"));
  CHECK(refused<UnreadToken<Unread::Marked<0, 1, 2, 3, 4>>>(
      "cannot be read (more than four tags of marks in one terminal)"));
  CHECK(refused<UnreadToken<Unread::MarkedRun>>(
      "MarkedRun cannot be read (a mark in a repetition counted past what the "
      "lexer unrolls)"));
  CHECK(refused<UnreadGrammar<Unread::Empty>>(
      "a character class matches no character"));
  CHECK(refused<UnreadGrammar<Unread::Gap>>("that they cannot test"));
  CHECK(refused<UnreadGrammar<Unread::LongGap>>(
      "a gap test's pattern is not regular"));
}

// What reads nothing before the first byte leaves the token to what follows.
void a_token_reads_some_text() {
  constexpr std::string_view why = "reads no text";
  CHECK(refused<UnreadToken<Unread::OnlyEcho>>(why));
  CHECK(!refused<UnreadToken<Unread::EchoFirst>>(why));
  CHECK(refused<UnreadToken<Unread::OnlyTurns>>(why));
  CHECK(!refused<UnreadToken<Unread::TurnsFirst>>(why));
  CHECK(!refused<UnreadToken<Unread::OpenFirst>>(why));
}

}  // namespace

int main() {
  a_capture_is_set_on_every_path();
  the_lexer_distinguishes_all_256_bytes();
  an_end_inside_a_character_waits_only_where_the_character_ends_the_token();
  texts_that_stop_at_other_characters_share_their_states();
  overlapping_runs_are_read_side_by_side(false);
  overlapping_runs_are_read_side_by_side(true);
  runs_that_meet_in_too_many_ways_are_read_by_the_matcher();
  small_runs_are_read_by_the_automaton();
  conditions_that_read_far_add_their_states();
  a_repetition_starts_with_its_item();
  an_unbounded_condition_is_read_beside_its_token();
  a_keyword_reads_on_only_for_its_own_condition();
  a_chain_of_terminal_calls_is_followed_once();
  a_cycle_of_terminals_is_read_once();
  a_closer_reads_as_its_literal();
  what_the_lexer_cannot_read_is_refused();
  a_token_reads_some_text();
  return cursiv::test::report("LexAutomaton_test");
}
