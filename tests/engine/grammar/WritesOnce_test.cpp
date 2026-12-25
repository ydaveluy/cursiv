#include "cursiv/engine/grammar/WritesOnce.hpp"

#include <array>
#include <cstddef>
#include <string_view>
#include <vector>

#include "cursiv/Check.hpp"
#include "cursiv/engine/grammar/GrammarImage.hpp"
#include "cursiv/engine/grammar/LowerDesc.hpp"
#include "cursiv/engine/grammar/Refused.hpp"
#include "cursiv/engine/grammar/View.hpp"
#include "cursiv/grammar/GrammarSpec.hpp"
#include "support/Stages.hpp"

namespace {

using namespace cursiv::engine::gen;
using support::stages::Binary;
using support::stages::Postfix;

struct UnorderedWrites : cursiv::GrammarSpec {
  struct Root : rule<create<Postfix>(lit<"x">) +
                     unordered(flag<&Postfix::marked>(lit<"?">),
                               nest<&Postfix::child>(
                                   flag<&Postfix::marked>(lit<"!">)))> {};
  using entry = Root;
};

struct AliasedOperands : cursiv::GrammarSpec {
  struct Primary : rule<create<Binary>(lit<"name">)> {};
  struct E : infix<Primary, Binary, left(lit<"+">), &Binary::child, &Binary::op,
                   &Binary::child> {};
  using entry = E;
};

template <class G>
void rejects_second_write(std::string_view message) {
  auto image = grammar_image<View<G>>();
  try {
    check_writes_once(image, kLowerDesc<G>);
    CHECK(false);
  } catch (const Refused& error) {
    CHECK(std::string_view(error.what()).find(message) !=
          std::string_view::npos);
  }
}

void a_member_written_twice_is_refused() {
  rejects_second_write<UnorderedWrites>("'marked' twice");
  rejects_second_write<AliasedOperands>("'child' twice");
}

void a_chain_of_rules_inherits_its_writes() {
  constexpr std::size_t n = 3000;
  std::vector<cursiv::engine::MemberDesc> members(n);
  std::vector<cursiv::engine::RowDesc> rows(n);
  std::vector<const cursiv::engine::RowDesc*> rowList;
  std::vector<ImageDesc> refs(n), flags(n), seqs(n);
  std::vector<std::array<const ImageDesc*, 2>> parts(n);
  std::vector<ImageStageDesc> stages(n);
  std::vector<ImageRuleDesc> rules(n);
  const ImageDesc word{.kind = ImageKind::lit};
  const ImageDesc* const words[] = {&word};
  for (std::size_t i = 0; i < n; ++i) {
    rows[i].member = &members[i];
    rowList.push_back(&rows[i]);
    flags[i] = {
        .kind = ImageKind::flag, .children = words, .row = &rows[997 * i % n]};
    if (i > 0) refs[i] = {.kind = ImageKind::ref, .rule = &rules[i - 1]};
    parts[i] = {&refs[i], &flags[i]};
    seqs[i] = {.kind = ImageKind::seq, .children = parts[i]};
    stages[i] = {.kind = ImageRuleKind::node, .body = &seqs[i]};
    rules[i].stage = &stages[i];
  }
  // The first rule of an image is its entry.
  const auto entered = [](const ImageRuleDesc& entry) {
    GrammarImage image;
    image.rule(entry);
    return image;
  };
  auto image = entered(rules.back());
  check_writes_once(image, {rowList});

  flags.back().row = flags[1].row;
  members[997].name = "repeated";
  auto repeated = entered(rules.back());
  try {
    check_writes_once(repeated, {rowList});
    CHECK(false);
  } catch (const Refused& error) {
    CHECK(std::string_view(error.what()).find("'repeated' twice") !=
          std::string_view::npos);
  }
}

}  // namespace

int main() {
  a_member_written_twice_is_refused();
  a_chain_of_rules_inherits_its_writes();
  return cursiv::test::report("WritesOnce_test");
}
