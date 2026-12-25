// The type-erased parser: a service reaches the grammar without knowing its
// type, and gets its AST.

#include <cstddef>
#include <cstring>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#if defined(__unix__) || defined(__APPLE__)
#include <sys/mman.h>
#include <unistd.h>
#endif
#include "cursiv/Check.hpp"
#include "cursiv/grammar/NextFeature.hpp"
#include "cursiv/parser/Parser.hpp"
#include "cursiv/syntax-tree/ParseDiagnostic.hpp"
#include "cursiv/syntax-tree/SourceTranslation.hpp"
#include "support/Throws.hpp"
#include "support/World.hpp"
#include "ws/generated/Workspace/Module.hpp"

namespace {

const cursiv::Parser& service() {
  return support::parser_of<&ws::generated::Workspace::createParser>();
}

// The type-erased grammar answers about records and tokens, all a service
// that does not know the grammar's type can ask.
void the_grammar_is_reachable_without_the_template() {
  const cursiv::Grammar& g = service().getGrammar();
  const cursiv::ParseResult r =
      service().parse("datatype String\n", cursiv::kNoCancel);
  CHECK(static_cast<bool>(r));
  const cursiv::Cst& cst = r.cst();
  // The root converts nothing; the name's leaf converts its terminal.
  CHECK(g.recordRule(cst[cst.entryRoot()]).empty());
  bool named = false;
  for (cursiv::NodeId id = 0; id < cst.size(); ++id)
    named = named || g.recordRule(cst[id]) == "ID";
  CHECK(named);
  // A terminal is spelled or it is named. Neither answers past the last one.
  std::uint16_t terminal = 1;
  for (; !g.terminalSpellings(terminal).empty() ||
         !g.terminalName(terminal).empty();
       ++terminal)
    CHECK(g.terminalSpellings(terminal).empty() ||
          g.terminalName(terminal).empty());
  CHECK(terminal > 2);
}

void a_parse_through_the_interface_builds_the_tree() {
  const std::string src = "datatype String\nentity A { x : String }\n";
  const cursiv::ParseResult through = service().parse(src, cursiv::kNoCancel);
  CHECK(static_cast<bool>(through));
  CHECK(through.value != nullptr);
  CHECK(through.diagnostics.empty());

  // The document declares one reference, and the result gives its handle.
  CHECK(through.references != nullptr);
  CHECK(through.references != nullptr &&
        through.references->handles.size() == 1);
  CHECK(through.accepted);
}

// Full parses and repairs must stop at the view's end and borrow its bytes.
void a_parse_reads_only_the_borrowed_view() {
  const std::string cases[] = {
      "datatype String\nentity A { x : String }\n",
      "datatype String\nentity A { x  String }\n",
      "datatype String\nentity \xE2\x82",
      std::string("datatype String\n// a") + '\0' + "b\n"};
  for (const std::string& text : cases) {
    const cursiv::ParseResult reference =
        service().parse(text, cursiv::kNoCancel);
    const auto check = [&](std::string_view view) {
      const cursiv::ParseResult actual =
          service().parse(view, cursiv::kNoCancel);
      CHECK(actual.accepted == reference.accepted);
      CHECK(actual.cst().text().data() == view.data());
      CHECK(actual.cst().text() == view);
      CHECK(actual.cst().size() == reference.cst().size());
      CHECK(actual.diagnostics.size() == reference.diagnostics.size());
      CHECK(actual.nodes().size() == reference.nodes().size());
      for (cursiv::NodeId i = 0;
           i < actual.cst().size() && i < reference.cst().size(); ++i)
        CHECK(std::memcmp(&actual.cst()[i], &reference.cst()[i],
                          sizeof(cursiv::CstNode)) == 0);
    };
    const std::string followed = text + "unexpected suffix";
    check(std::string_view(followed.data(), text.size()));
    auto exact = std::make_unique<char[]>(text.size());
    std::memcpy(exact.get(), text.data(), text.size());
    check(std::string_view(exact.get(), text.size()));
#if defined(__unix__) || defined(__APPLE__)
    // End the view immediately before an unreadable page: even a one-byte
    // overread must fail.
    const long pageSize = sysconf(_SC_PAGESIZE);
    CHECK(pageSize > 0 && text.size() < static_cast<std::size_t>(pageSize));
    if (pageSize <= 0 || text.size() >= static_cast<std::size_t>(pageSize))
      continue;
    const auto page = static_cast<std::size_t>(pageSize);
    void* region = mmap(nullptr, 2 * page, PROT_READ | PROT_WRITE,
                        MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    CHECK(region != MAP_FAILED);
    if (region == MAP_FAILED) continue;
    char* const end = static_cast<char*>(region) + page;
    const bool protectedEnd = mprotect(end, page, PROT_NONE) == 0;
    CHECK(protectedEnd);
    if (protectedEnd) {
      std::memcpy(end - text.size(), text.data(), text.size());
      check(std::string_view(end - text.size(), text.size()));
    }
    CHECK(munmap(region, 2 * page) == 0);
#endif
  }
  const cursiv::ParseResult empty = service().parse({}, cursiv::kNoCancel);
  CHECK(empty.cst().text().empty() && empty.cst().text().data() != nullptr);
}

// A repair reports through the interface exactly as it does under it.
void a_broken_text_still_answers() {
  const std::string src = "datatype String\nentity A { x  String }\n";
  const cursiv::ParseResult r = service().parse(src, cursiv::kNoCancel);
  CHECK(!r.diagnostics.empty());
  CHECK(r.value != nullptr);
  CHECK(r.cst().recovered());
  // A repair keeps its whole record through the type-erased interface: a kind
  // and a place, not just a count.
  const cursiv::ParseDiagnostic& d = r.diagnostics.front();
  CHECK(d.kind != cursiv::DiagnosticKind::ConversionError);
  CHECK(d.end >= d.begin);
  CHECK(d.element != cursiv::kNoElement);
}

// One vector serves several questions: each answer replaces the last.
void an_answer_replaces_the_one_before() {
  const std::string src = "entity A { x : String }\n";
  const cursiv::ParseResult r = service().parse(src, cursiv::kNoCancel);
  std::vector<cursiv::NextFeature> reused;
  for (const auto at : {src.find('{'), src.find('}'), src.size()}) {
    const auto caret = static_cast<cursiv::TextOffset>(at);
    std::vector<cursiv::NextFeature> own;
    service().nextFeaturesAt(r.cst(), caret, caret, own, cursiv::kNoCancel);
    service().nextFeaturesAt(r.cst(), caret, caret, reused, cursiv::kNoCancel);
    CHECK(!own.empty());
    CHECK(reused == own);
  }
}

// Cancellation is observed before any work starts.
void a_cancelled_token_stops_the_parse() {
  cursiv::CancellationTokenSource source;
  source.request_stop();
  CHECK(support::throws<cursiv::OperationCancelled>(
      [&] { (void)service().parse("datatype String\n", source.get_token()); }));
}

}  // namespace

int main() {
  the_grammar_is_reachable_without_the_template();
  a_parse_through_the_interface_builds_the_tree();
  a_parse_reads_only_the_borrowed_view();
  a_broken_text_still_answers();
  an_answer_replaces_the_one_before();
  a_cancelled_token_stops_the_parse();
  return cursiv::test::report("Parser_test");
}
