
#include "cursiv/grammar/DefaultGrammarSource.hpp"

#include <algorithm>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

#include "cursiv/Check.hpp"
#include "cursiv/engine/generator/GrammarPrinter.hpp"
#include "cursiv/grammar/GrammarSpec.hpp"
#include "cursiv/syntax-tree/AstNode.hpp"
#include "cursiv/utils/ctstring.hpp"
#include "support/GrammarDump.hpp"

namespace source_test {

using namespace cursiv;
using cursiv::engine::gen::dump_wrapped;
using cursiv::engine::gen::GrammarDump;
namespace left {
struct ID : cursiv::detail::TerminalRule<GrammarSpec::lit<"left">> {};
}  // namespace left
namespace right {
struct ID : cursiv::detail::TerminalRule<GrammarSpec::lit<"right">> {};
}  // namespace right
struct Node : AstNode {
  string_view ID;
};
struct G : GrammarSpec {
  struct z : terminal<lit<"ignored">> {};
  struct Atom : rule<ref<left::ID> + ref<right::ID>> {};
  struct Recursive;
  struct Branch : rule<ref<Atom> + option(ref<Recursive>)> {};
  struct Recursive : rule<ref<Branch> | ref<Atom>> {};
  struct TextOnly : rule<assign<&Node::ID>(lit<"ID">) + cr<"z">> {};
  struct Root : rule<ref<Recursive> + ref<TextOnly>> {};
  using entry = Root;
  using ignored = z;
};
struct Overridden : extends<G> {
  using overrides = list<replace<left::ID, terminal<ref<right::ID>>>>;
};

// The same data layout as emitted source, with storage owned by this fixture.
struct Source {
  GrammarDump dump;
  std::string wrapped;
  std::vector<cursiv::detail::GrammarSourceRule> rules;
  explicit Source(GrammarDump value)
      : dump(std::move(value)), wrapped(dump_wrapped(dump.text)) {
    for (const auto& rule : dump.rules)
      rules.push_back(
          {rule.name, std::string_view(dump.text).substr(rule.begin, rule.size),
           rule.dependencies});
  }
  DefaultGrammarSource service() const {
    return DefaultGrammarSource({wrapped, rules});
  }
  std::string_view ruleText(std::string_view name) const {
    return std::ranges::find(rules, name,
                             &cursiv::detail::GrammarSourceRule::name)
        ->text;
  }
};

void exact_dependencies_and_cycles() {
  Source fixture(support::dump_indexed<G>());
  const auto source = fixture.service();
  CHECK(source.grammarText() == dump_wrapped(support::dump_compiled<G>()));
  CHECK(source.ruleNames().front() == "Root");
  CHECK(source.ruleClosure("missing", cursiv::kNoCancel).empty());

  // Neither the member ID, the quoted ID nor the charset z calls a rule.
  CHECK(source.ruleClosure("TextOnly", cursiv::kNoCancel) ==
        fixture.ruleText("TextOnly"));
  CHECK(fixture.ruleText("z").starts_with("terminal z:"));
  CHECK(fixture.ruleText("source_test::right::ID") ==
        "terminal source_test::right::ID: 'right';");
  const std::string atom =
      std::string(fixture.ruleText("Atom")) + '\n' +
      std::string(fixture.ruleText("ID")) + '\n' +
      std::string(fixture.ruleText("source_test::right::ID"));
  CHECK(source.ruleClosure("Atom", cursiv::kNoCancel) == atom);

  // The diamond reaches Atom twice and the cycle reaches Recursive again;
  // each rule appears only once, in first-encounter order.
  CHECK(source.ruleClosure("Recursive", cursiv::kNoCancel) ==
        std::string(fixture.ruleText("Recursive")) + '\n' +
            std::string(fixture.ruleText("Branch")) + '\n' + atom);
}

void overrides_change_the_graph() {
  Source fixture(support::dump_indexed<Overridden>());
  const auto source = fixture.service();
  CHECK(source.ruleClosure("ID", cursiv::kNoCancel) ==
        std::string(fixture.ruleText("ID")) + '\n' +
            std::string(fixture.ruleText("source_test::right::ID")));
}

}  // namespace source_test

int main() {
  source_test::exact_dependencies_and_cycles();
  source_test::overrides_change_the_graph();
  return cursiv::test::report("DefaultGrammarSource_test");
}
