#include "cursiv/engine/generator/Generate.hpp"

#include <filesystem>
#include <string>

#include "cursiv/Check.hpp"
#include "cursiv/engine/grammar/View.hpp"
#include "cursiv/grammar/GrammarSpec.hpp"
#include "support/ScratchFolder.hpp"
#include "support/Stages.hpp"

namespace {

using support::stages::Postfix;

struct NodeEntry : cursiv::GrammarSpec {
  struct Root : rule<create<Postfix>(lit<"a">)> {};
  using entry = Root;
};

struct TextEntry : cursiv::GrammarSpec {
  struct Root : rule<lit<"a"> + lit<"b">> {};
  using entry = Root;
};

// What the generator of `G` returns, and whether it wrote its sources.
template <class G>
int generated(bool& wrote) {
  namespace gen = cursiv::engine::gen;
  const auto folder = support::scratch_folder("generate");
  std::string name = "generator";
  std::string directory = folder.string();
  char* arguments[] = {name.data(), directory.data()};
  auto image = gen::grammar_image<gen::View<G>>();
  const int status = gen::generate(image, gen::kLowerDesc<G>,
                                   {"t", "", "T", "t", "", ""}, 2, arguments);
  wrote = std::filesystem::exists(folder / "Ast.cpp");
  return status;
}

void an_entry_that_builds_no_node_is_refused() {
  bool wrote = false;
  CHECK(generated<NodeEntry>(wrote) == 0);
  CHECK(wrote);
  CHECK(generated<TextEntry>(wrote) == 1);
  CHECK(!wrote);
}

}  // namespace

int main() {
  an_entry_that_builds_no_node_is_refused();
  return cursiv::test::report("Generate_test");
}
