// Default converters and Parts, end to end through a real parse.

#include "cursiv/grammar/Conversion.hpp"

#include <algorithm>
#include <array>
#include <cfenv>
#include <charconv>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <map>
#include <memory>
#include <new>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include "aball/generated/All/Module.hpp"
#include "conv/generated/G/Module.hpp"
#include "conv/generated/G/Table.hpp"
#include "core/syntax-tree/AstBuilderGrammars.hpp"
#include "core/syntax-tree/ConvertGrammars.hpp"
#include "cursiv/Check.hpp"
#include "cursiv/ParseHelper.hpp"
#include "cursiv/engine/parser/Parse.hpp"
#include "cursiv/engine/parser/Repairer.hpp"
#include "cursiv/execution/TaskScheduler.hpp"
#include "cursiv/grammar/Grammar.hpp"
#include "cursiv/parser/Parser.hpp"
#include "cursiv/references/NameProvider.hpp"
#include "cursiv/syntax-tree/AstMetaData.hpp"
#include "cursiv/syntax-tree/AstNode.hpp"
#include "cursiv/syntax-tree/AstWalk.hpp"
#include "cursiv/syntax-tree/Cst.hpp"
#include "cursiv/syntax-tree/CstBuilder.hpp"
#include "cursiv/syntax-tree/CstNode.hpp"
#include "cursiv/syntax-tree/CstRun.hpp"
#include "cursiv/syntax-tree/ParseDiagnostic.hpp"
#include "cursiv/syntax-tree/ParseResult.hpp"
#include "cursiv/syntax-tree/ParseResultBuilder.hpp"
#include "cursiv/utils/CaseFold.hpp"
#include "cursiv/utils/TypeName.hpp"
#include "cursiv/validation/ValidationAcceptor.hpp"
#include "cursiv/validation/ValidationRegistry.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/ReferenceDescriptionProvider.hpp"
#include "cursiv/workspace/TextDocument.hpp"
#include "support/Throws.hpp"
#include "support/World.hpp"

namespace {

using namespace tconv;

const cursiv::Parser& engine() {
  return support::parser_of<&tconv::generated::G::createParser>();
}

// That grammar as a language of `world`.
cursiv::CoreServices& conv_language(support::World<>& world) {
  return support::add_language<cursiv::CoreServices>(
      world.shared, {"conv", {".conv"}, {}}, generated::G::createParser(),
      generated::G::createAstReflection());
}

void keyword_template_converters_compile_and_parse() {
  const auto result = cursiv::test::expectCleanParse(engine(), "keyword is");
  const auto* value = result.valueAs<tconv::comp::N>();
  CHECK(value && value->name == "is");
}

// A data rule with a separator -- `some(ref<IDT>, lit<".">)` matches one IDT,
// then repeats `lit<"."> + ref<IDT>` -- exactly the shape Parts is built for.
const cursiv::Parser& separated() {
  return support::parser_of<&tab::generated::All::createParser>();
}

void defaults() {
  auto i = cursiv::default_converter<std::int32_t>::convert("123");
  CHECK(i && *i.value == 123);
  auto o = cursiv::default_converter<std::int8_t>::convert("999");  // overflow
  CHECK(!o && !o.error.empty());
  auto f = cursiv::default_converter<double>::convert("2.5");
  CHECK(f && *f.value == 2.5);
  auto b = cursiv::default_converter<bool>::convert("true");
  CHECK(b && *b.value);
  auto b2 = cursiv::default_converter<bool>::convert("false");
  CHECK(b2 && !*b2.value);
  auto upper = cursiv::default_converter<bool>::convert("TRUE");
  CHECK(upper && *upper.value);
  auto mixed = cursiv::default_converter<bool>::convert("FaLsE");
  CHECK(mixed && !*mixed.value);
  // Only true and false are read.
  auto bx = cursiv::default_converter<bool>::convert("nope");
  CHECK(!bx && !bx.error.empty());
  auto sv = cursiv::default_converter<std::string_view>::convert("xyz");
  CHECK(sv && *sv.value == "xyz");
  auto bad = cursiv::default_converter<std::int32_t>::convert("abc");
  CHECK(!bad && !bad.error.empty());
}

void nested_text_joins_preserve_every_view() {
  cursiv::ParseResult result(cursiv::Cst{"name"});
  const cursiv::detail::AstMetaData meta{};
  cursiv::ParseResultBuilder builder(result, meta);
  std::string expected = "name";
  std::string_view text = "name";
  cursiv::ParseResultBuilder::Joined last;
  std::vector<std::pair<std::string_view, std::string>> retained;
  for (unsigned i = 0; i < 64; ++i) {
    const std::string_view prefix = i % 2 ? "a." : "";
    const std::string_view suffix = i % 2 ? "" : ".b";
    text = builder.keepText(std::array{prefix, text, suffix}, &last);
    expected = std::string(prefix) + expected + std::string(suffix);
    retained.emplace_back(text, expected);
  }
  const auto slice = text.substr(10, 5);
  const auto name =
      builder.keepText(std::array{slice, std::string_view{"!"}}, &last);
  CHECK(name == std::string(slice) + "!");
  for (const auto& [view, original] : retained) CHECK(view == original);
}

void text_helpers_keep_empty_values_present() {
  const cursiv::Document document(
      cursiv::TextDocument::create("file:///kept", "kept", 0, ""));
  const auto copied = document.keepText(std::string_view{});
  CHECK(copied.empty() && copied.data() != nullptr);

  std::string text = "value";
  const auto owned = document.keepText(text);
  text[0] = 'x';
  CHECK(owned == "value");

  // Parts whose sizes add up past what memory can hold are refused before a
  // byte of them is read.
  const std::string_view half(text.data(),
                              std::numeric_limits<std::size_t>::max() / 2 + 1);
  CHECK(support::throws<std::bad_alloc>(
      [&] { (void)document.keepText(half, half); }));
}

void converters_answer_classes_of_their_own() {
  const int before = values::Tracked::live;
  {
    const auto parsed = cursiv::test::expectCleanParse(
        engine(),
        "values %1 %22 %333 ; maybe %4 either %5 ^6 ~abcd $7 $8 $9 #payload "
        "@1 , @2 then @3 <123> sets @5 @5 @6 maps @7 @7 @8");
    const auto* doc = parsed.valueAs<values::Doc>();
    CHECK(doc != nullptr);
    if (doc != nullptr) {
      CHECK(doc->one.raw == "%1");
      CHECK(doc->many.size() == 2 && doc->many[1].raw == "%333" &&
            doc->many[1].parts[0] == 4);
      CHECK(doc->maybe.has_value() && doc->maybe->raw == "%4");
      CHECK(std::holds_alternative<values::Tracked>(doc->either) &&
            std::get<values::Tracked>(doc->either).raw == "%5");
      CHECK(doc->guarded.raw == "^6");
      CHECK(doc->id.bytes[1] == 'a');
      CHECK(doc->price.text() == "$7" && doc->prices.size() == 2 &&
            doc->prices[1].text() == "$9");
      CHECK(doc->payload != nullptr && doc->payload->bytes == "#payload");
      CHECK(doc->pieces.size() == 3 && doc->pieces[2] == "@2");
      CHECK(doc->forwarded.size() == 1 && doc->forwarded[0] == "@3");
      CHECK((doc->numbers == std::vector<int>{1, 2, 3}));
      CHECK(doc->tagged.size() == 2 && doc->tagged.contains("@6"));
      CHECK(doc->counted.size() == 2 && doc->counted.at("@7") == 2);
    }
    CHECK(values::Tracked::live > before);
  }
  CHECK(values::Tracked::live == before);
  {
    // A refusing converter: the member keeps its default, and a diagnostic says
    // so.
    const auto parsed = engine().parse(
        "values %1 ; either %2 ^0 ~a $1 #x @1 then @2 <0>", cursiv::kNoCancel);
    const auto* doc = parsed.valueAs<values::Doc>();
    CHECK(doc != nullptr && doc->guarded.raw.empty() && doc->numbers.empty());
    CHECK(parsed.diagnostics.size() == 2);
  }
  CHECK(values::Tracked::live == before);
}

void a_class_reached_by_two_paths_is_one_node() {
  const auto reflection = tconv::generated::G::createAstReflection();
  const auto parsed = cursiv::test::expectCleanParse(
      engine(), "diamond first : int &hello second : text &world");
  const auto* doc = parsed.valueAs<diamond::Doc>();
  CHECK(doc != nullptr && doc->fields.size() == 2);
  if (doc == nullptr || doc->fields.size() != 2) return;
  const cursiv::AstNode* const node = doc->fields[1];
  CHECK(node->parent == doc);
  const auto* const named = cursiv::ast_cast<diamond::Named>(node);
  const auto* const typed = cursiv::ast_cast<diamond::Typed>(node);
  const auto* const documented = cursiv::ast_cast<diamond::Documented>(node);
  CHECK(named != nullptr && named->name == "second");
  CHECK(typed != nullptr && typed->type == "text" && typed->name == "second");
  CHECK(documented != nullptr && documented->doc == "&WORLD" &&
        documented->name == "second");
  CHECK(cursiv::ast_cast<diamond::Doc>(node) == nullptr);
  std::size_t count = 1;
  cursiv::visitAllContents(*reflection, *parsed.value,
                           [&](cursiv::AstNode&) { ++count; });
  CHECK(count == 3);
}

// A reference targets the shared class, and a check filed over one path runs on
// the node both paths reach.
struct DiamondChecks {
  mutable int typed = 0;
  void onTyped(const diamond::Typed& node, cursiv::ValidationAcceptor&) const {
    if (!node.name.empty() && !node.type.empty()) ++typed;
  }
};

void a_class_reached_by_two_paths_links_and_validates() {
  support::World<> world;
  auto& language = conv_language(world);
  const DiamondChecks checks;
  language.validationRegistry->registerChecks<&DiamondChecks::onTyped>(checks);
  const cursiv::Document* const document = world.built(
      "file:///a.conv",
      "diamond first : int &hello second : text &world use second use missing");
  const auto* const doc = document->parseResult.valueAs<diamond::Doc>();
  CHECK(doc != nullptr && doc->fields.size() == 2 && doc->uses.size() == 2);
  if (doc == nullptr || doc->fields.size() != 2 || doc->uses.size() != 2)
    return;
  const diamond::Named* const target = doc->uses[0]->target.get();
  CHECK(target != nullptr && target->name == "second");
  CHECK(target == cursiv::ast_cast<diamond::Named>(doc->fields[1]));
  CHECK(doc->uses[1]->target.get() == nullptr);
  CHECK(checks.typed == 2);
}

// A node the parser did not build says nothing of where its bases sit, whether
// its tag was written by hand or never.
void a_node_typed_by_hand_is_cast_too() {
  diamond::Hand hand;
  cursiv::AstNode& node = hand;
  const diamond::Named* const named = &hand;
  node.type = &cursiv::kAstTypeTag<diamond::Hand>;
  CHECK(cursiv::ast_cast<diamond::Named>(&node) == named);
  node.type = nullptr;
  CHECK(cursiv::detail::ast_cast_unchecked<const diamond::Named>(&node) ==
        named);
}

// The view holds what is written and the `string` what it means.
void a_terminal_feeds_a_view_and_a_decoded_string() {
  const std::string source = R"(chain "a\\b" "a\\b")";
  const auto parsed = cursiv::test::expectCleanParse(engine(), source);
  const auto* doc = parsed.valueAs<chain::Doc>();
  CHECK(doc != nullptr);
  if (doc == nullptr) return;
  CHECK(doc->raw == R"(a\\b)");
  CHECK(doc->raw.data() == source.data() + source.find('a', 6));
  CHECK(doc->decoded == "ab");
}

// A data rule passes a built string on to a class made from it, as a converter
// on the rule itself would.
void a_passed_on_string_builds_a_class() {
  const auto parsed = cursiv::test::expectCleanParse(
      engine(), R"(chain "a" "b" @tag owned tagged @word)");
  const auto* doc = parsed.valueAs<chain::Doc>();
  CHECK(doc != nullptr && doc->boxed.text == "tag" &&
        doc->owned.text == "owned");
  const auto* tagged =
      doc != nullptr ? std::get_if<chain::Boxed>(&doc->tagged) : nullptr;
  CHECK(tagged != nullptr && tagged->text == "word");
}

// A class with no empty state fills an optional and a list, and a converter
// answering a whole list of variants fills it at once.
void a_value_with_no_default_constructor_fills_a_list() {
  const auto parsed = cursiv::test::expectCleanParse(
      engine(), R"(chain "a" "b" $one $two $three #word)");
  const auto* doc = parsed.valueAs<chain::Doc>();
  CHECK(doc != nullptr);
  if (doc == nullptr) return;
  CHECK(doc->first.has_value() && doc->first->text == "one");
  CHECK(doc->rest.size() == 2 && doc->rest[1].text == "three");
  CHECK(doc->mixed.size() == 2 &&
        std::get<std::string>(doc->mixed[1]) == "word");
}

// Written where it stands, and nothing past it.
void a_direct_member_with_no_empty_state_is_written_in_place() {
  const auto parsed =
      cursiv::test::expectCleanParse(engine(), R"(chain "a" "b" !word)");
  const auto* doc = parsed.valueAs<chain::Doc>();
  CHECK(doc != nullptr);
  if (doc == nullptr) return;
  CHECK(doc->only.text == "word");
  CHECK(doc->guard == 0);
}

// `as<T>` makes a `T` first: the member that takes it does not widen the range.
void a_named_type_converts_before_the_member_takes_it() {
  // An integer is a fair value for a floating member.
  const auto ratio =
      cursiv::test::expectCleanParse(engine(), R"(chain "a" "b" ratio 3)");
  const auto* whole = ratio.valueAs<chain::Doc>();
  CHECK(whole != nullptr && whole->ratio == 3.0);
  const auto fits =
      cursiv::test::expectCleanParse(engine(), R"(chain "a" "b" small 127)");
  const auto* doc = fits.valueAs<chain::Doc>();
  CHECK(doc != nullptr && doc->wide == 127);
  const auto wide =
      engine().parse(R"(chain "a" "b" small 128)", cursiv::kNoCancel);
  CHECK(!wide.diagnostics.empty());
  const auto* refused = wide.valueAs<chain::Doc>();
  CHECK(refused != nullptr && refused->wide == -1);
}

// A list and an optional build the value in place: it needs no assignment.
void a_value_never_assigned_fills_a_list() {
  const auto parsed = cursiv::test::expectCleanParse(
      engine(), R"(chain "a" "b" constant =first =second =third)");
  const auto* doc = parsed.valueAs<chain::Doc>();
  CHECK(doc != nullptr);
  if (doc == nullptr) return;
  CHECK(doc->constText.has_value() && doc->constText->text == "first");
  CHECK(doc->constTexts.size() == 2 && doc->constTexts[1].text == "third");
  // An optional a converter answers whole builds its value in place too.
  const auto whole =
      engine().parse(R"(chain "a" "b" constant |whole)", cursiv::kNoCancel);
  const auto* answered = whole.valueAs<chain::Doc>();
  CHECK(whole && answered != nullptr && answered->constText.has_value() &&
        answered->constText->text == "whole");
}

// A rule that passes on a value with no empty state.
void a_passed_on_value_needs_no_empty_state() {
  const auto parsed =
      cursiv::test::expectCleanParse(engine(), R"(chain "a" "b" pass $word)");
  const auto* doc = parsed.valueAs<chain::Doc>();
  CHECK(doc != nullptr && doc->passed.has_value() &&
        doc->passed->text == "word");
}

void a_variant_with_no_empty_state_takes_its_alternative() {
  const auto parsed = cursiv::test::expectCleanParse(
      engine(), R"(chain "a" "b" pick !one !two 7)");
  const auto* doc = parsed.valueAs<chain::Doc>();
  CHECK(doc != nullptr);
  if (doc == nullptr) return;
  CHECK(std::get<chain::Ident>(doc->pick).text == "one");
  CHECK(doc->picks.size() == 2 &&
        std::get<chain::Ident>(doc->picks[0]).text == "two" &&
        std::get<std::int64_t>(doc->picks[1]) == 7);
}

// A converter may decide the alternative, or that there is no value at all.
void a_converter_answers_a_member_whole() {
  const auto parsed = cursiv::test::expectCleanParse(
      engine(), R"(chain "a" "b" answer ?word ?one ?two maybe *some)");
  const auto* doc = parsed.valueAs<chain::Doc>();
  CHECK(doc != nullptr);
  if (doc == nullptr) return;
  CHECK(std::get<std::string>(doc->answer) == "word");
  CHECK(doc->answers.size() == 2 &&
        std::get<std::int64_t>(doc->answers[0]) == 1 &&
        std::get<std::string>(doc->answers[1]) == "two");
  CHECK(doc->maybe == "some");
  const auto none =
      cursiv::test::expectCleanParse(engine(), R"(chain "a" "b" maybe *none)");
  const auto* empty = none.valueAs<chain::Doc>();
  CHECK(empty != nullptr && !empty->maybe.has_value());
}

void a_member_takes_what_it_can_be_assigned() {
  const auto parsed =
      cursiv::test::expectCleanParse(engine(), R"(chain "a" "b" latch @word)");
  const auto* doc = parsed.valueAs<chain::Doc>();
  CHECK(doc != nullptr && doc->latch.text == "word");
  // A root of another class is not one of these.
  CHECK(parsed.valueAs<deep::Box>() == nullptr);
}

void a_final_class_still_converts() {
  const auto parsed = cursiv::test::expectCleanParse(
      engine(), R"(chain "a" "b" trimmed ^word)");
  const auto* doc = parsed.valueAs<chain::Doc>();
  CHECK(doc != nullptr && doc->trimmed == "word");
}

// Describing the references of a long chain costs the tree's size, not size
// times depth, which would take far longer than ten parses.
void the_references_of_a_deep_tree_are_described_in_one_walk() {
  constexpr std::size_t kDepth = 48000;
  const auto word = [](std::size_t n) {
    std::string out = "n";
    for (; n != 0; n /= 26) out += static_cast<char>('a' + n % 26);
    return out;
  };
  std::string text;
  for (std::size_t i = 0; i < kDepth; ++i)
    text += "[item " + word(i) + " see " + word(i) + " ";
  text.append(kDepth, ']');
  support::World<> world;
  // On one thread, so that no other shares the cost.
  world.shared.taskScheduler = std::make_unique<cursiv::TaskScheduler>(0);
  const auto& language = conv_language(world);
  const cursiv::Document* const document =
      world.built("file:///deep.conv", text);
  CHECK(document->diagnostics.empty());
  const auto fastest = [](const auto& run) {
    auto best = std::chrono::steady_clock::duration::max();
    for (int round = 0; round < 5; ++round) {
      const auto begin = std::chrono::steady_clock::now();
      run();
      best = std::min(best, std::chrono::steady_clock::now() - begin);
    }
    return best;
  };
  const auto parsed =
      fastest([&] { (void)language.parser->parse(text, cursiv::kNoCancel); });
  std::size_t rows = 0;
  const auto described = fastest([&] {
    rows = language.referenceDescriptionProvider
               ->createDescriptions(*document, cursiv::kNoCancel)
               .size();
  });
  CHECK(rows == kDepth);
  CHECK(described < 10 * parsed);
}

// Diamonds on diamonds: a base reached by several paths is one base.
namespace diamonds {
template <int N>
struct Level;
template <int N, int Side>
struct Path : cursiv::VirtualExtends<Level<N>> {};
template <int N>
struct Level : cursiv::VirtualExtends<Path<N - 1, 0>, Path<N - 1, 1>> {};
template <>
struct Level<0> : cursiv::VirtualExtends<cursiv::AstNode> {};
static_assert(cursiv::detail::bases_of<Level<2>>::kCount == 2 * 3 + 1);
}  // namespace diamonds

void a_class_of_many_paths_states_each_base_once() {
  diamonds::Level<2> node;
  cursiv::AstNode* const base = cursiv::detail::set_type_tag(node);
  const auto direct = base->type->directBases();
  CHECK(base->type->bases[1] == &cursiv::kAstTypeTag<diamonds::Level<1>>);
  CHECK(direct.size() == 2);
  if (direct.size() == 2) {
    CHECK((direct.front() == &cursiv::kAstTypeTag<diamonds::Path<1, 0>>));
    CHECK((direct.back() == &cursiv::kAstTypeTag<diamonds::Path<1, 1>>));
  }
  const auto* const path = cursiv::ast_cast<diamonds::Path<1, 1>>(base);
  CHECK(path == static_cast<const diamonds::Path<1, 1>*>(&node));
  const auto* const low = cursiv::ast_cast<diamonds::Level<0>>(base);
  CHECK(low == static_cast<const diamonds::Level<0>*>(&node));
}

// The node a reference resolves to, whichever candidate that is.
void a_reference_names_its_target_without_a_type() {
  support::World<> world;
  conv_language(world);
  const cursiv::Document* const document = world.built(
      "file:///target.conv", "diamond first : int &hello use first use none");
  const auto* const doc = document->parseResult.valueAs<diamond::Doc>();
  CHECK(doc != nullptr && doc->uses.size() == 2);
  if (doc == nullptr || doc->uses.size() != 2) return;
  CHECK(doc->uses[0]->target.target() == doc->fields[0]);
  CHECK(doc->uses[1]->target.target() == nullptr);
}

// A class whose `name` is a `string` declares a name as one with a view does.
static_assert(cursiv::detail::has_name_member<diamond::Named>);

// A node's destructor may read what its `string_view` members name: the
// document holds that text, and lets its nodes go first.
void a_document_keeps_its_text_past_its_nodes() {
  const std::size_t before = chain::Doc::read;
  {
    support::World<> world;
    conv_language(world);
    world.built("file:///chain.conv",
                R"(chain "abcdefghijklmnopqrstuvwxyz" "b")");
  }
  CHECK(chain::Doc::read != before);
}

// `vector<boolean>` is `std::vector<bool>`, whose elements are not `bool&`.
void a_list_of_booleans_holds_its_values() {
  const auto parsed =
      cursiv::test::expectCleanParse(engine(), "diamond bits + - +");
  const auto* doc = parsed.valueAs<diamond::Doc>();
  CHECK(doc != nullptr && doc->bits == std::vector<bool>({true, false, true}));
}

void empty_materialized_members_keep_their_value() {
  for (const std::string_view text :
       {"materialized \"\" ``", "materialized \"ab\" `cd`"}) {
    const auto parsed = cursiv::test::expectCleanParse(engine(), text);
    const auto* doc = parsed.valueAs<materialized::Doc>();
    CHECK(doc != nullptr);
    if (doc == nullptr) continue;
    CHECK(doc->copied == (text == "materialized \"\" ``" ? "" : "ab"));
    CHECK(doc->written == (text == "materialized \"\" ``" ? "" : "cd"));
  }
}

// Parts that are all present but convert to empty text still write the
// member: only a member no conversion reached holds the null view.
void empty_joined_parts_keep_their_value() {
  const auto parsed =
      cursiv::test::expectCleanParse(engine(), "blank \"\" \"\"");
  const auto* value = parsed.valueAs<comp::N>();
  CHECK(value != nullptr);
  if (value == nullptr) return;
  CHECK(value->name.empty() && value->name.data() != nullptr);
  const std::string_view text = "blank \"\" name";
  const auto single = engine().parse(text, cursiv::kNoCancel);
  const auto* named = single.valueAs<comp::N>();
  CHECK(single && named && named->name == "name" &&
        named->name.data() == text.data() + 9);
  const auto joined = engine().parse("blank \"ab\" \"cd\"", cursiv::kNoCancel);
  const auto* both = joined.valueAs<comp::N>();
  CHECK(joined && both && both->name == "abcd");
}

void floating_conversion_ignores_host_rounding() {
  struct Restore {
    int mode = std::fegetround();
    ~Restore() { std::fesetround(mode); }
  } restore;
  for (const int mode : {
           FE_TONEAREST,
#ifdef FE_DOWNWARD
           FE_DOWNWARD,
#endif
#ifdef FE_UPWARD
           FE_UPWARD,
#endif
#ifdef FE_TOWARDZERO
           FE_TOWARDZERO,
#endif
       }) {
    CHECK(std::fesetround(mode) == 0);
    for (const auto& [text, expected] :
         {std::pair{"0.1", 0.1}, std::pair{"-0.1", -0.1},
          std::pair{"00000000000000000000.1", 0.1}, std::pair{"42", 42.0}}) {
      const auto converted = cursiv::default_converter<double>::convert(text);
      CHECK(converted && *converted.value == expected);
    }
  }
}

// std::from_chars refuses a leading '+' for every arithmetic type; the
// default converter strips at most one so an optional-sign grammar's "+5"
// converts like "5" instead of failing, without accepting "++5".
void leading_plus() {
  auto plus = cursiv::default_converter<std::int32_t>::convert("+5");
  CHECK(plus && *plus.value == 5);
  auto plusplus = cursiv::default_converter<std::int32_t>::convert("++5");
  CHECK(!plusplus && !plusplus.error.empty());
  CHECK(!cursiv::default_converter<std::int32_t>::convert("+-5"));
  CHECK(!cursiv::default_converter<float>::convert("+-2.5"));
  CHECK(!cursiv::default_converter<double>::convert("+-2.5"));
  auto minus = cursiv::default_converter<std::int32_t>::convert("-5");
  CHECK(minus && *minus.value == -5);  // untouched
  auto plusf = cursiv::default_converter<double>::convert("+2.5");
  CHECK(plusf && *plusf.value == 2.5);
}

// Only the AstNode vocabulary's numbers get a default converter: not the
// wide character types, nor plain `char`, which would read "7" as 7.
void char_like_excluded() {
  static_assert(!cursiv::detail::has_default_convert<char>);
  static_assert(!cursiv::detail::has_default_convert<wchar_t>);
  static_assert(!cursiv::detail::has_default_convert<char8_t>);
  static_assert(!cursiv::detail::has_default_convert<char16_t>);
  static_assert(!cursiv::detail::has_default_convert<char32_t>);
  // int8/uint8 (signed/unsigned char) are numbers in the vocabulary and
  // keep their default converter -- this is not "every integer type minus
  // the character ones", it is exactly the AstNode vocabulary's set.
  static_assert(cursiv::detail::has_default_convert<std::int8_t>);
  static_assert(cursiv::detail::has_default_convert<std::uint8_t>);
  static_assert(cursiv::detail::from_chars_number<std::int8_t>);
  static_assert(!cursiv::detail::from_chars_number<char>);
  // ...and text is a `string_view` of the document, or a `string` with a copy.
  static_assert(cursiv::detail::has_default_convert<std::string_view>);
  static_assert(cursiv::detail::has_default_convert<std::string>);
}

// An enum's default conversion is its enumerator names, read through
// reflection -- no converter needed to write one from plain text.
using Vis = tab::enm::Vis;

void enum_defaults() {
  auto p = cursiv::default_converter<Vis>::convert("priv");
  CHECK(p && *p.value == Vis::priv);
  auto q = cursiv::default_converter<Vis>::convert("pub");
  CHECK(q && *q.value == Vis::pub);
  auto bad = cursiv::default_converter<Vis>::convert("nope");
  CHECK(!bad && bad.error.find("enumerator") != std::string::npos);
  static_assert(cursiv::detail::has_default_convert<Vis>);
  // An enumeration with no fixed underlying type holds few values: only they
  // are probed.
  enum Plain { alpha, beta };
  auto b = cursiv::default_converter<Plain>::convert("beta");
  CHECK(b && *b.value == beta);

  enum class Label : std::uint8_t { Item, ITEM, Other };
  Label found{};
  CHECK(cursiv::detail::find_enumerator("ITEM", found) && found == Label::ITEM);
  CHECK(!cursiv::detail::find_enumerator("item", found, &cursiv::foldedEqual));
  CHECK(cursiv::detail::find_enumerator("other", found, &cursiv::foldedEqual) &&
        found == Label::Other);
}

// The probe is a window of values, not the run [0, 64): a sentinel below zero
// and a flag set's single bits above it are enumerators like any other.
enum class Sign { negative = -3, zero = 0, positive = 3 };
enum class Perm : unsigned { none = 0, read = 1, write = 64, exec = 256 };

void enumerators_outside_the_first_run() {
  auto n = cursiv::default_converter<Sign>::convert("negative");
  CHECK(n && *n.value == Sign::negative);
  auto z = cursiv::default_converter<Sign>::convert("zero");
  CHECK(z && *z.value == Sign::zero);
  auto w = cursiv::default_converter<Perm>::convert("write");
  CHECK(w && *w.value == Perm::write);
  auto x = cursiv::default_converter<Perm>::convert("exec");
  CHECK(x && *x.value == Perm::exec);
  // The window is bounded, and what falls outside has no spellable name.
  static_assert(cursiv::detail::kEnumProbeMin < 0 &&
                cursiv::detail::kEnumProbeMax > 256);
}

// An enumerator is read by its name, letters past ASCII included.
enum class Season { Été = 0, hiver = 1 };

void an_enumerator_name_past_ascii_converts() {
  auto e = cursiv::default_converter<Season>::convert("Été");
  CHECK(e && *e.value == Season::Été);
  auto h = cursiv::default_converter<Season>::convert("hiver");
  CHECK(h && *h.value == Season::hiver);
}

void a_repair_invents_no_value() {
  // `state` stands where a name was expected: the whole word is noise.
  for (const auto text :
       {"init state Off end", "init state\tOff end", "init state\nOff end"}) {
    const cursiv::ParseResult r = engine().parse(text, cursiv::kNoCancel);
    CHECK(r.cst().recovered());
    const auto* n = r.valueAs<inv::N>();
    CHECK(n != nullptr);
    // Neither resuming inside `state` nor joining it to `Off` may evade the
    // leading !kw<"state">, which already refused the original spelling.
    if (n != nullptr) CHECK(n->name == "Off");
  }

  // The sound document reads the same value, with no repair at all.
  const cursiv::ParseResult c =
      engine().parse("init Off end", cursiv::kNoCancel);
  CHECK(c.accepted);
  CHECK(!c.cst().recovered());
  const auto* m = c.valueAs<inv::N>();
  CHECK(m != nullptr && m->name == "Off");
}

void a_leaf_converter_composes() {
  const cursiv::ParseResult r = engine().parse("a . 'b'", cursiv::kNoCancel);
  CHECK(r.accepted);
  const auto* n = r.valueAs<comp::N>();
  CHECK(n != nullptr);
  // "a.b", not "a.'b'": the quotes are not part of what the parts denote.
  if (n != nullptr) CHECK(n->name == "a.b");
}

void repaired_text_reaches_only_the_values_that_can_read_it() {
  for (const auto text : {"quoted 'abc", "a.'abc", "keyword ix"}) {
    comp::unquoteCalls = 0;
    const auto r = engine().parse(text, cursiv::kNoCancel);
    const auto* node = r.valueAs<comp::N>();
    CHECK(r.accepted && r.cst().recovered());
    CHECK(node && node->name.empty());
    CHECK(comp::unquoteCalls == 0);
  }
  const auto raw = engine().parse("raw ~abc", cursiv::kNoCancel);
  const auto* view = raw.valueAs<comp::N>();
  CHECK(raw.cst().recovered() && view && view->name == "~abc");
  const auto joined = engine().parse("joined a . ~abc", cursiv::kNoCancel);
  const auto* owned = joined.valueAs<materialized::Doc>();
  CHECK(joined.cst().recovered() && owned && owned->copied == "a.~abc");
  materialized::partCalls = 0;
  const auto count = engine().parse("count a . ~abc", cursiv::kNoCancel);
  const auto* counted = count.valueAs<chain::Doc>();
  CHECK(count.cst().recovered() && counted && counted->wide == -1);
  CHECK(materialized::partCalls == 0);
  const auto sound = engine().parse("count a . ~abc~", cursiv::kNoCancel);
  counted = sound.valueAs<chain::Doc>();
  CHECK(sound.diagnostics.empty() && counted && counted->wide > 0);
  CHECK(materialized::partCalls == 1);
  comp::unquoteCalls = 0;
  const auto valid = engine().parse("quoted 'abc'", cursiv::kNoCancel);
  const auto* converted = valid.valueAs<comp::N>();
  CHECK(valid.diagnostics.empty() && converted && converted->name == "abc");
  CHECK(comp::unquoteCalls == 1);
}

void a_repaired_token_with_a_matching_spelling_converts() {
  namespace g = tconv::generated::G;
  using namespace cursiv::engine;
  const auto terminal = [](std::string_view name) {
    for (std::uint16_t t = 0; t < g::kTables.terminalCount; ++t)
      if (engine().getGrammar().terminalName(t) == name) return t;
    return kNoToken;
  };
  cursiv::Cst cst;
  CHECK(parse({g::kTables, g::kAst, g::kGrammar}, "a.'abc'", cst,
              cursiv::kNoCancel));
  cursiv::CstBuilder tree(cst);
  auto& run = tree.stream();
  for (cursiv::NodeId i = 0; i < cst.size(); ++i) {
    auto& leaf = run.at(i);
    if (leaf.subtreeSize != 1 || cst.text(leaf) != "'abc'") continue;
    cursiv::Cst scratch;
    auto& tape = cursiv::CstBuilder(scratch).stream();
    Repairer m(g::kTables, cst.text(), tape, cursiv::kNoCancel);
    const auto t = terminal("QUOTED");
    CHECK(t != kNoToken);
    if (t == kNoToken) return;
    auto written = token(leaf.begin, m.src + leaf.end, t);
    written.head |= kReplaced;
    m.shift(0, leaf.element(), written);
    leaf = tape.at(0);
    CHECK(leaf.isRecovered());
    tree.noteRepair(cursiv::DiagnosticKind::Replaced, t, leaf.begin, leaf.end);
    break;
  }
  comp::unquoteCalls = 0;
  const auto result =
      AstBuilder::build(g::kAst, std::move(cst), cursiv::kNoCancel);
  const auto* node = result.valueAs<comp::N>();
  CHECK(result.cst().recovered() && node && node->name == "a.abc");
  CHECK(comp::unquoteCalls == 1);

  const auto layer = terminal("LAYER");
  CHECK(layer != kNoToken);
  if (layer == kNoToken) return;
  cursiv::CstRun tape;
  Machine m(g::kTables, "[[]]..", tape, cursiv::kNoCancel);
  for (unsigned end = 1; end <= 6; ++end)
    CHECK((m.reads_as(token(0, m.src + end, layer), layer) !=
           Machine::kUnread) == (end >= 4));

  for (std::uint16_t t = 0; t < g::kTables.terminalCount; ++t) {
    const auto words = engine().getGrammar().terminalSpellings(t);
    if (std::ranges::find(words, "is") == words.end()) continue;
    for (const std::string_view text : {"is", "is ", "isx"}) {
      Machine word(g::kTables, text, tape, cursiv::kNoCancel);
      CHECK((word.reads_as(token(0, word.src + 2, t), t) != Machine::kUnread) ==
            (text != "isx"));
    }
    return;
  }
  CHECK(false);
}

// A call that read nothing still gives its parent the text it converts to,
// in a grammar where no converter takes parts.
void an_empty_call_gives_its_text() {
  const cursiv::ParseResult none =
      cursiv::test::expectCleanParse(engine(), "emptycall abc");
  const auto* n0 = none.valueAs<comp::N>();
  CHECK(n0 != nullptr);
  if (n0 != nullptr) CHECK(n0->name == "noneabc");
  const cursiv::ParseResult some =
      cursiv::test::expectCleanParse(engine(), "emptycall ! abc");
  const auto* n1 = some.valueAs<comp::N>();
  CHECK(n1 != nullptr);
  if (n1 != nullptr) CHECK(n1->name == "!abc");
}

// A converter that reads nothing is run alone: the calls below its record, here
// one that refuses its text, are not its input.
void a_converter_without_input_runs_no_call() {
  for (const char* const text : {"fixed !ab.c/d", "fixed !az.c/d"}) {
    const cursiv::ParseResult r =
        cursiv::test::expectCleanParse(engine(), text);
    const auto* n = r.valueAs<comp::N>();
    CHECK(n != nullptr);
    if (n != nullptr) CHECK(n->name == "fixed/d");
  }
}

void parts_on_data_rule() {
  // The value is what the parts denote, and the engine joins them: spaced
  // apart, the trivia between them is not part of the name.
  const cursiv::ParseResult r =
      separated().parse("$nest pub a . b", cursiv::kNoCancel);
  CHECK(r.accepted);
  const auto* n1 = r.valueAs<tab::nested::N>();
  CHECK(n1 != nullptr && n1->name == "a.b");

  // No spaces: the same value, and the view is a slice of the source rather
  // than a freshly built buffer -- nothing was said differently, so nothing
  // is copied.
  const cursiv::ParseResult r2 =
      separated().parse("$nest pub a.b", cursiv::kNoCancel);
  CHECK(r2.accepted);
  const std::string_view src = r2.cst().text();
  const auto* n2 = r2.valueAs<tab::nested::N>();
  CHECK(n2 != nullptr && n2->name == "a.b");
  CHECK(n2->name.data() >= src.data() &&
        n2->name.data() + n2->name.size() <= src.data() + src.size());
}

void data_value_is_the_language() {
  const std::string src =
      "a.b ; c /*x*/ . d ; e . f / g . h ; i /*y*/ . j ! 'quoted'";
  const cursiv::ParseResult r = engine().parse(src, cursiv::kNoCancel);
  CHECK(r.accepted);
  const auto* d = static_cast<const dv::Doc*>(r.value);
  CHECK(d != nullptr);
  if (d == nullptr) return;
  CHECK(d->a == "a.b");
  CHECK(d->b == "c.d");
  CHECK(d->c == "e.f/g.h");
  CHECK(d->r.refText == "i.j");
  CHECK(d->quote == "quoted");
  // Atoms that do not touch are joined into the shared pool, alive as long
  // as the `ParseResult`; atoms that touch stay a slice of the caller's buffer.
  const std::string_view doc = r.cst().text();
  const auto in_doc = [&](std::string_view v) {
    return v.data() >= doc.data() &&
           v.data() + v.size() <= doc.data() + doc.size();
  };
  CHECK(in_doc(d->a));                    // "a.b": the atoms touch
  CHECK(!in_doc(d->b) && !in_doc(d->c));  // joined into the pool
  CHECK(!in_doc(d->r.refText));
}

// `fast_decimal` either declines or gives the same 64 bits as
// `std::from_chars`. A divergence and an over-acceptance are told apart.
std::uint64_t bits_of(double d) {
  std::uint64_t u = 0;
  std::memcpy(&u, &d, sizeof u);
  return u;
}

int diverged = 0;
int over_accepted = 0;
int took_fast = 0;
int cases = 0;

void differential(std::string_view t) {
  ++cases;
  double fast = 0.0;
  if (!cursiv::detail::fast_decimal(t, fast)) return;
  ++took_fast;
  double slow = 0.0;
  const auto [p, ec] = std::from_chars(t.data(), t.data() + t.size(), slow);
  if (ec != std::errc{} || p != t.data() + t.size()) {
    ++over_accepted;
    std::printf("FAIL over-accepted '%.*s'\n", static_cast<int>(t.size()),
                t.data());
    return;
  }
  if (bits_of(fast) != bits_of(slow)) {
    ++diverged;
    std::printf("FAIL diverged '%.*s': fast=%.17g slow=%.17g\n",
                static_cast<int>(t.size()), t.data(), fast, slow);
  }
}

void clinger_is_from_chars() {
  // The adversaries first, one by one: the signs and the bare forms, the two
  // sides of every window bound (10^22 in, 10^23 out; 2^53 in, 2^53+1 out),
  // the extremes of the format, and the spellings that must fall through.
  for (const char* s : {"0",
                        "-0",
                        "0.0",
                        "-0.0",
                        ".5",
                        "-.5",
                        "5.",
                        "5",
                        "42",
                        "-42",
                        "+1",
                        "1e22",
                        "1E22",
                        "1e23",
                        "1e-22",
                        "1e-23",
                        "1e+22",
                        "9007199254740992",
                        "9007199254740993",
                        "1.7976931348623157e308",
                        "5e-324",
                        "1e999",
                        "-1e999",
                        "2.2250738585072014e-308",
                        "0.1",
                        "3.141592653589793",
                        "1234567890123456789",
                        "12345678901234567890",
                        "1e",
                        "e5",
                        ".",
                        "-",
                        "",
                        "inf",
                        "nan",
                        "0x1p3",
                        "1 ",
                        " 1",
                        "1.2.3",
                        "1e1e1"})
    differential(s);

  // Then the sweep: splitmix64, so the corpus is byte-identical on every run
  // and machine.
  std::uint64_t rng = 0xC1149E12ULL;
  const auto next = [&rng] {
    std::uint64_t z = (rng += 0x9E3779B97F4A7C15ULL);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
  };
  char buf[64];
  for (int i = 0; i < 300000; ++i) {
    const std::uint64_t r = next();
    const int shape = static_cast<int>(r % 5);
    int n = 0;
    switch (shape) {
      case 0:  // an integer, up to 20 digits: straddles the 19-digit bound
        n = std::snprintf(buf, sizeof buf, "%llu",
                          static_cast<unsigned long long>(
                              next() >> static_cast<int>(next() % 64)));
        break;
      case 1:  // a fixed-point value, 0 to 17 fraction digits
        n = std::snprintf(
            buf, sizeof buf, "%.*f", static_cast<int>(next() % 18),
            static_cast<double>(static_cast<std::int64_t>(next())) /
                static_cast<double>(1 + (next() % 1000000)));
        break;
      case 2:  // scientific, the exponent straddling the [-22, 22] window
        n = std::snprintf(buf, sizeof buf, "%llue%+d", (next() % 1000000000ULL),
                          static_cast<int>(next() % 81) - 40);
        break;
      case 3:  // a 20-digit significand: the accumulator must refuse it
        n = std::snprintf(buf, sizeof buf, "%020llu",
                          static_cast<unsigned long long>(next()));
        break;
      default:  // %e, the round-trip spelling
        n = std::snprintf(
            buf, sizeof buf, "%.17e",
            static_cast<double>(static_cast<std::int64_t>(next())) * 1e-9);
        break;
    }
    if (n > 0) differential(std::string_view(buf, static_cast<std::size_t>(n)));
  }
  std::printf(
      "  clinger: %d spellings, %d took the fast path (%.1f%%), "
      "%d divergences, %d over-acceptances\n",
      cases, took_fast,
      100.0 * static_cast<double>(took_fast) / static_cast<double>(cases),
      diverged, over_accepted);
  CHECK(diverged == 0);
  CHECK(over_accepted == 0);
  CHECK(took_fast > cases / 4);  // the path must actually be taken

  // And the same through the public converter the grammars use.
  auto a = cursiv::default_converter<double>::convert("42");
  CHECK(a && *a.value == 42.0);
  auto b = cursiv::default_converter<double>::convert("1e999");
  CHECK(!b && !b.error.empty());
  auto c = cursiv::default_converter<double>::convert("0.1");
  CHECK(c && bits_of(*c.value) == bits_of(0.1));
  auto e = cursiv::default_converter<double>::convert("1.2.3");
  CHECK(!e && !e.error.empty());
  // float keeps the library call -- decimal -> double -> float would round
  // twice, so the fast path is not offered for it.
  auto f = cursiv::default_converter<float>::convert("0.1");
  CHECK(f && *f.value == 0.1f);
}
}  // namespace

int main() {
  cursiv::test::countExpectations();
  defaults();
  keyword_template_converters_compile_and_parse();
  text_helpers_keep_empty_values_present();
  nested_text_joins_preserve_every_view();
  converters_answer_classes_of_their_own();
  a_class_reached_by_two_paths_is_one_node();
  a_class_reached_by_two_paths_links_and_validates();
  a_node_typed_by_hand_is_cast_too();
  a_list_of_booleans_holds_its_values();
  a_terminal_feeds_a_view_and_a_decoded_string();
  a_passed_on_string_builds_a_class();
  a_value_with_no_default_constructor_fills_a_list();
  a_direct_member_with_no_empty_state_is_written_in_place();
  a_named_type_converts_before_the_member_takes_it();
  a_value_never_assigned_fills_a_list();
  a_passed_on_value_needs_no_empty_state();
  a_variant_with_no_empty_state_takes_its_alternative();
  a_converter_answers_a_member_whole();
  a_member_takes_what_it_can_be_assigned();
  a_final_class_still_converts();
  the_references_of_a_deep_tree_are_described_in_one_walk();
  a_class_of_many_paths_states_each_base_once();
  a_reference_names_its_target_without_a_type();
  a_document_keeps_its_text_past_its_nodes();
  empty_materialized_members_keep_their_value();
  empty_joined_parts_keep_their_value();
  floating_conversion_ignores_host_rounding();
  leading_plus();
  char_like_excluded();
  enum_defaults();
  enumerators_outside_the_first_run();
  an_enumerator_name_past_ascii_converts();
  parts_on_data_rule();
  a_leaf_converter_composes();
  repaired_text_reaches_only_the_values_that_can_read_it();
  a_repaired_token_with_a_matching_spelling_converts();
  an_empty_call_gives_its_text();
  a_converter_without_input_runs_no_call();
  a_repair_invents_no_value();
  data_value_is_the_language();
  clinger_is_from_chars();
  return cursiv::test::report("Conversion_test");
}
