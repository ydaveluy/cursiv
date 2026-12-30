// The default tools over a real workspace of two documents, one broken,
// answered through JSON.

#include "cursiv/DefaultMcpService.hpp"

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <span>
#include <stdexcept>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "caret/generated/Caret/GrammarSource.hpp"
#include "caret/generated/Caret/Module.hpp"
#include "cursiv/Check.hpp"
#include "cursiv/McpServer.hpp"
#include "cursiv/McpToolKit.hpp"
#include "cursiv/mcp/LspMcpService.hpp"
#include "cursiv/protocol/Types.hpp"
#include "cursiv/references/DefaultLinker.hpp"
#include "cursiv/references/DefaultScopeComputation.hpp"
#include "cursiv/references/ScopeProvider.hpp"
#include "cursiv/runtime/LanguageClient.hpp"
#include "cursiv/runtime/LanguageServer.hpp"
#include "cursiv/services/CoreServices.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/utils/FunctionRef.hpp"
#include "cursiv/utils/JsonValue.hpp"
#include "cursiv/validation/DocumentValidator.hpp"
#include "cursiv/validation/ValidationAcceptor.hpp"
#include "cursiv/validation/ValidationCategory.hpp"
#include "cursiv/validation/ValidationRegistry.hpp"
#include "cursiv/workspace/AstNodeDescription.hpp"
#include "cursiv/workspace/DefaultWorkspaceLock.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/DocumentBuilder.hpp"
#include "cursiv/workspace/DocumentState.hpp"
#include "cursiv/workspace/Documents.hpp"
#include "cursiv/workspace/MemoryFileSystemProvider.hpp"
#include "cursiv/workspace/ServiceRequirement.hpp"
#include "cursiv/workspace/TextDocument.hpp"
#include "cursiv/workspace/WorkspaceLock.hpp"
#include "support/Mcp.hpp"
#include "support/RecordingClient.hpp"
#include "support/WorkspaceWorld.hpp"
#include "wordslr/generated/Suite/GrammarSource.hpp"
#include "wordslr/generated/Suite/Module.hpp"
#include "workspace/core/ast.hpp"
#include "workspace/lsp/LspModule.hpp"
#include "ws/generated/Workspace/GrammarSource.hpp"
#include "ws/generated/Workspace/Module.hpp"

namespace lsp = cursiv::lsp;

namespace {

using support::Answer;
using support::ask;
using support::at;
using support::call_tool;
using support::contains;
using support::fails;
using support::result_of;
using support::says;
using support::send_tool;

std::size_t count(std::string_view text, std::string_view needle) {
  std::size_t found = 0;
  for (std::size_t i = text.find(needle); i != std::string_view::npos;
       i = text.find(needle, i + 1))
    ++found;
  return found;
}

}  // namespace

namespace {

constexpr std::string_view kA = "file:///w/a.ws";
constexpr std::string_view kB = "file:///w/b.ws";
constexpr std::string_view kC = "file:///w/c.ws";

// The generated module a language reads with: the workspace's unless another
// is named.
struct GeneratedModule {
  std::unique_ptr<cursiv::Parser> (*parser)() =
      &ws::generated::Workspace::createParser;
  std::unique_ptr<cursiv::AstReflection> (*reflection)() =
      &ws::generated::Workspace::createAstReflection;
  const cursiv::GrammarSource* source =
      &ws::generated::Workspace::kGrammarSource;
};

constexpr GeneratedModule kCaret{&tcaret::generated::Caret::createParser,
                                 &tcaret::generated::Caret::createAstReflection,
                                 &tcaret::generated::Caret::kGrammarSource};

// The default lock, with a hook around each read the test thread makes outside
// a write, ranked from 1.
struct HookedLock final : cursiv::DefaultWorkspaceLock {
  using DefaultWorkspaceLock::DefaultWorkspaceLock;

  void write(WriteAction action) override {
    const bool mine = std::this_thread::get_id() == owner;
    if (mine) ++writing;
    DefaultWorkspaceLock::write(action);
    if (mine) --writing;
  }
  void read(ReadAction action,
            const cursiv::CancellationToken& token) override {
    hooked([&] { DefaultWorkspaceLock::read(action, token); });
  }
  void readDocument(std::string_view uri,
                    cursiv::ServiceRequirement requirement,
                    DocumentReadAction action,
                    const cursiv::CancellationToken& token) override {
    hooked([&] {
      DefaultWorkspaceLock::readDocument(uri, requirement, action, token);
    });
  }
  void readWorkspace(cursiv::DocumentState state, ReadAction action,
                     const cursiv::CancellationToken& token) override {
    hooked([&] { DefaultWorkspaceLock::readWorkspace(state, action, token); });
  }

  std::thread::id owner = std::this_thread::get_id();
  int writing = 0;
  int reads = 0;
  std::function<void(int)> before;
  std::function<void(int)> after;

 private:
  void hooked(cursiv::FunctionRef<void()> read) {
    if (std::this_thread::get_id() != owner || writing != 0) return read();
    const int rank = ++reads;
    if (before) before(rank);
    read();
    if (after) after(rank);
  }
};

struct World : support::World<> {
  cursiv::DefaultMcpService service{shared, {"test-mcp", "0"}};

  World() { addLanguage("workspace", {".ws"}); }

  void addLanguage(
      std::string id, std::vector<std::string> extensions,
      std::string diagnostic = {}, GeneratedModule from = {},
      const std::function<void(cursiv::CoreServices&)>& tweak = {}) {
    (void)support::add_language<cursiv::CoreServices>(
        shared, {std::move(id), std::move(extensions), {}}, from.parser(),
        from.reflection(), [&](cursiv::CoreServices& language) {
          language.grammarSource = from.source;
          if (!diagnostic.empty())
            language.validationRegistry->registerAfterDocument(
                [message = std::move(diagnostic)](
                    const cursiv::Document&, cursiv::ValidationAcceptor& accept,
                    const cursiv::CancellationToken&) {
                  accept.diagnostic(cursiv::TextRange{0, 0},
                                    cursiv::DiagnosticSeverity::Warning,
                                    message);
                });
          if (tweak) tweak(language);
        });
  }

  // Adds a language whose documents `check` judges.
  void addChecked(std::string id, cursiv::DocumentCheck check,
                  const cursiv::ValidationCategory& category = cursiv::kFast) {
    std::vector<std::string> extensions{"." + id};
    addLanguage(std::move(id), std::move(extensions), {}, {},
                [&](cursiv::CoreServices& language) {
                  language.validationRegistry->registerAfterDocument(
                      std::move(check), &category);
                });
  }

  cursiv::McpServer server() const {
    return std::move(*service.createServer());
  }

  void build(const std::vector<std::pair<std::string_view, std::string_view>>&
                 documents) const {
    support::build(shared, documents);
  }
};

// One workspace for the whole test: building it is slow, and the tools only
// read it.
World& world() {
  static const auto w = [] {
    auto made = std::make_unique<World>();
    made->build({{kA, "datatype D\nentity A { x : D }\n"},
                 {kB, "entity B { y : Missing }\n"},
                 {kC, "entity C { z : "}});
    return made;
  }();
  return *w;
}

void diagnostics_report_the_broken_documents_only() {
  const auto server = world().server();
  const Answer answer = call_tool(server, "get-diagnostics", "{}");
  CHECK(!answer.isError);
  CHECK(contains(answer.text, "b.ws"));
  CHECK(contains(answer.text, "[error at 1:"));
  CHECK(!contains(answer.text, "a.ws"));
  CHECK(call_tool(server, "get-diagnostics", R"({"directory":""})").text ==
        answer.text);
}

// A folder or a file of the workspace narrows the answer. One that holds no
// document has nothing to say about errors.
void diagnostics_tell_a_clean_folder_from_an_unknown_one() {
  World own;
  own.build({{"file:///w/clean/a.ws", "datatype D\n"},
             {"file:///w/broken/b.ws", "entity B { y : Missing }\n"}});
  const auto server = own.server();
  const auto answer = [&](std::string_view directory) {
    return call_tool(server, "get-diagnostics",
                     R"({"directory":")" + std::string(directory) + R"("})");
  };
  for (const std::string_view held :
       {"file:///w/clean", "file:///w/clean/a.ws"})
    CHECK(answer(held) == Answer{"No diagnostics found."});
  for (const std::string_view held :
       {"file:///w/broken", "file:///w/broken/b.ws", "file:///w"})
    CHECK(says(answer(held), "[error at 1:16] "));
  for (const std::string_view unknown :
       {"file:///w/brokn", "file:///w/clean/b.ws"})
    CHECK(answer(unknown) ==
          Answer{std::string(unknown) +
                     " holds no document of the workspace; the 'documents' "
                     "tool lists them",
                 true});

  World empty;
  empty.build({});
  CHECK(call_tool(empty.server(), "get-diagnostics", "{}") ==
        Answer{"the workspace holds no document", true});
}

// A document that was not validated is not said to be clean.
void diagnostics_count_the_documents_not_validated() {
  World own;
  own.shared.documentBuilder->updateBuildOptions().validation = false;
  own.build({{kA, "entity A { x : Missing }\n"}, {kB, "datatype D\n"}});
  const auto server = own.server();
  const auto answer = [&] {
    return call_tool(server, "get-diagnostics", "{}").text;
  };
  CHECK(answer() ==
        "2 document(s) not validated: their diagnostics are unknown\n");
  own.shared.documentBuilder->updateBuildOptions().validation = true;
  own.build({{kC, "datatype E\n"}});
  const std::string caughtUp = answer();
  CHECK(contains(caughtUp, "[error at 1:16]") &&
        !contains(caughtUp, "not validated"));
}

// An answer lists the first 200 diagnostics over all its files, counts the
// others, and says how to reach them.
void diagnostics_are_cut_past_a_count() {
  const auto broken = [](int entities) {
    std::string text;
    for (int i = 0; i < entities; ++i)
      text += "entity E" + std::to_string(i) + " { x : Missing }\n";
    return text;
  };
  const auto listed = [](const Answer& answer) {
    return count(answer.text, "[error at");
  };
  World own;
  own.build({{kA, broken(150)}, {kB, broken(80)}, {kC, broken(3)}});
  const auto server = own.server();
  const Answer all = call_tool(server, "get-diagnostics", "{}");
  CHECK(!all.isError && listed(all) == 200);
  CHECK(contains(all.text, "a.ws\n") && contains(all.text, "b.ws\n") &&
        !contains(all.text, "c.ws"));
  CHECK(all.text.ends_with(
      "\n... 33 more diagnostic(s) elided (narrow with 'directory')\n"));
  const Answer one =
      call_tool(server, "get-diagnostics", R"({"directory":"file:///w/b.ws"})");
  CHECK(listed(one) == 80 && !contains(one.text, "elided"));
  // One file alone cannot be narrowed.
  World single;
  single.build({{kA, broken(250)}, {kB, "datatype D\n"}});
  CHECK(call_tool(single.server(), "get-diagnostics", "{}")
            .text.ends_with("\n... 50 more diagnostic(s) elided\n"));
  // A text has nothing to be narrowed by.
  const Answer text =
      call_tool(server, "validate",
                R"({"languageId":"workspace","text":)" +
                    cursiv::JsonValue(broken(210)).toJsonString() + "}");
  CHECK(listed(text) == 210);
}

// A caller with no editor gets the title of each fix: those of a repaired
// error, and the spelling of a failed reference.
void diagnostics_name_their_fixes() {
  World own;
  own.build({{"file:///w/f.ws",
              "datatype String\nentity F { x : Strng }\n"
              "entity G { y  String }\n"}});
  const Answer answer = call_tool(own.server(), "get-diagnostics", "{}");
  CHECK(says(answer, "-- fix: Insert ':'\n"));
  CHECK(says(answer, "-- fix: Replace with 'String'\n"));
}

// One answer spells its first linking errors only, however many documents it
// lists: every error is listed, the later ones without their fixes.
void diagnostics_spell_one_budget_per_answer() {
  std::vector<std::pair<std::string, std::string>> documents{
      {"file:///w/string.ws", "datatype String\n"}};
  for (int i = 0; i < 128; ++i)
    documents.emplace_back("file:///w/f" + std::to_string(i) + ".ws",
                           "entity F" + std::to_string(i) + " { x : Strng }\n");
  World own;
  own.build({documents.begin(), documents.end()});
  const Answer answer = call_tool(own.server(), "get-diagnostics", "{}");
  CHECK(!answer.isError);
  CHECK(count(answer.text, "[error at") == 128);
  CHECK(count(answer.text, "-- fix: Replace with 'String'") == 64);
}

void symbols_list_the_exported_names() {
  const auto server = world().server();
  const Answer all = call_tool(server, "symbols", "{}");
  CHECK(!all.isError);
  CHECK(contains(all.text, "D (DataType)"));
  CHECK(contains(all.text, "A (Entity)"));
  CHECK(contains(all.text, "a.ws:"));
  const Answer filtered = call_tool(server, "symbols", R"({"query":"d"})");
  CHECK(contains(filtered.text, "D (DataType)"));
  CHECK(!contains(filtered.text, "A (Entity)"));

  // The case is ignored beyond ASCII too.
  World own;
  own.build({{kA,
              "datatype \xC3\x89\x63ole\nentity Z\xC3\xA8\x62re { x : "
              "\xC3\x89\x63ole }\n"}});
  const auto unicode = own.server();
  for (const std::string_view query :
       {R"({"query":"\u00e9cole"})", R"({"query":"\u00c9COLE"})"}) {
    const Answer found = call_tool(unicode, "symbols", query);
    CHECK(contains(found.text, "\xC3\x89\x63ole (DataType)"));
    CHECK(!contains(found.text, "(Entity)"));
  }
  const Answer zebra = call_tool(unicode, "symbols", R"({"query":"Z\u00c8"})");
  CHECK(contains(zebra.text, "Z\xC3\xA8\x62re (Entity)"));

  // A sigma matches in each of its forms, wherever the query cuts the name.
  World greek;
  greek.build({{kA, "datatype ΟΔΟΣΑ\n"}});
  for (const std::string_view query :
       {R"({"query":"ΟΔΟΣ"})", R"({"query":"οδος"})", R"({"query":"δοσα"})"})
    CHECK(contains(call_tool(greek.server(), "symbols", query).text,
                   "ΟΔΟΣΑ (DataType)"));

  // The names nearest to the query come first, so the cut spares them.
  World wide;
  std::string text;
  for (int i = 0; i < 250; ++i)
    text += "datatype MyItem" + std::to_string(i) + "\n";
  wide.build({{kA, text + "datatype ItemList\ndatatype Item\n"}});
  const Answer near =
      call_tool(wide.server(), "symbols", R"({"query":"item"})");
  CHECK(near.text.starts_with("Item (DataType)"));
  CHECK(near.text.find("\nItemList (DataType)") < near.text.find("\nMyItem"));
  CHECK(near.text.ends_with(
      "\n... 52 more symbol(s) elided (narrow with 'query')\n"));
}

void expected_at_names_the_member_being_filled() {
  const Answer answer =
      call_tool(world().server(), "expected-at", at(kC, 1, 16));
  CHECK(says(answer, "a reference that fills 'type', to:\n"));
  CHECK(contains(answer.text, "\n  D (DataType)\n"));
  // The name itself is no reference: it is named by its token.
  CHECK(call_tool(world().server(), "expected-at", at(kC, 1, 8)) ==
        Answer{"in place of 'C'\nID (token)  fills 'name'\n"});
}

// A caret ending a word the author is still typing is asked in its place:
// `ent` completes to `entity`, and the answer says what it replaces instead
// of offering `entity` behind it.
void expected_at_answers_in_place_of_the_word_typed() {
  World own;
  own.build({{"file:///w/w.ws", "datatype D\nent"}});
  const Answer answer =
      call_tool(own.server(), "expected-at", at("file:///w/w.ws", 2, 4));
  CHECK(says(answer, "in place of 'ent'"));
  CHECK(contains(answer.text, "'entity'"));
}

// The name a reference reads is replaced whole, wherever the caret stands in
// it; a declared one is not a reference.
void expected_at_answers_in_place_of_the_whole_name_of_a_reference() {
  World own;
  own.build({{kA,
              "package p { package q { datatype Inner } }\n"
              "entity A { x : p.q.Inner }\n"}});
  const auto server = own.server();
  const Answer whole = call_tool(server, "expected-at", at(kA, 2, 25));
  CHECK(says(whole,
             "in place of 'p.q.Inner'\na reference that fills 'type', to:\n"));
  CHECK(contains(whole.text, "\n  A (Entity)\n"));
  for (const int column : {16, 17, 18, 19, 20, 22})
    CHECK(call_tool(server, "expected-at", at(kA, 2, column)) == whole);
  own.build({{kB, "package p.q { }\n"}});
  CHECK(call_tool(server, "expected-at", at(kB, 1, 12)) ==
        Answer{"in place of 'q'\nID (token)\n"});
}

// A comment holds nothing the grammar reads.
void expected_at_offers_nothing_inside_a_comment() {
  World own;
  own.build({{kA, "datatype D // a note\nentity A { /* b */ x : D }\n"}});
  const auto server = own.server();
  for (const auto& [line, column] :
       {std::pair{1, 13}, {1, 16}, {1, 21}, {2, 15}})
    CHECK(call_tool(server, "expected-at", at(kA, line, column)) ==
          Answer{"nothing may be written at this position"});
  CHECK(contains(call_tool(server, "expected-at", at(kA, 2, 12)).text, "'}'"));
}

// A terminal that reads a choice of words is answered by each word, in both
// of its forms, as the data rule reading the same words is by its keywords.
void expected_at_spells_the_words_of_a_terminal() {
  World own;
  own.addLanguage("words", {".words"}, {},
                  {&twords::generated::Suite::createParser,
                   &twords::generated::Suite::createAstReflection,
                   &twords::generated::Suite::kGrammarSource});
  own.build({{"file:///w/b.words", "branch:\na "},
             {"file:///w/w.words", "whole:\na "},
             {"file:///w/r.words", "rule:\na "}});
  const auto server = own.server();
  for (const std::string_view uri :
       {"file:///w/b.words", "file:///w/w.words", "file:///w/r.words"}) {
    const Answer answer = call_tool(server, "expected-at", at(uri, 2, 3));
    CHECK(says(answer, "'TRUE'"));
    CHECK(contains(answer.text, "'FALSE'"));
    CHECK(!contains(answer.text, "(token)"));
  }
}

// The declarations a reference can name are cut past a count.
void expected_at_cuts_a_long_scope() {
  std::string types;
  for (int i = 0; i < 210; ++i)
    types += "datatype T" + std::to_string(i) + "\n";
  World own;
  own.build({{kA, "entity A { x : "}, {kB, types}});
  const Answer cut = call_tool(own.server(), "expected-at", at(kA, 1, 16));
  CHECK(count(cut.text, "\n  ") == 200);
  CHECK(cut.text.ends_with(" (DataType)\n... more declarations elided\n"));
}

void documents_list_the_store() {
  const Answer answer = call_tool(world().server(), "documents", "{}");
  CHECK(says(answer, "a.ws\n"));
  CHECK(contains(answer.text, "b.ws  1 diagnostic(s)\n"));
}

// Of an open document only, the version says something. A long list is cut, and
// a directory reaches the others.
void documents_are_cut_past_a_count() {
  std::vector<std::pair<std::string, std::string>> files{
      {"file:///w/deep/open.ws", "datatype D\n"}};
  for (int i = 100; i < 310; ++i)
    files.emplace_back("file:///w/a" + std::to_string(i) + ".ws",
                       "datatype D" + std::to_string(i) + "\n");
  World own;
  own.build({files.begin(), files.end()});
  own.shared.documents->getDocument(files.front().first)->isOpen = true;
  const auto server = own.server();
  const Answer all = call_tool(server, "documents", "{}");
  CHECK(count(all.text, "file:///w/a") == 200);
  CHECK(all.text.ends_with(
      "a299.ws\n... 11 more document(s) elided (narrow with 'directory')\n"));
  CHECK(call_tool(server, "documents", R"({"directory":"file:///w/deep"})") ==
        Answer{"file:///w/deep/open.ws  open  version 0\n"});
  CHECK(fails(call_tool(server, "documents", R"({"directory":"/none"})"),
              "holds no document of the workspace"));
}

// What the workspace holds is readable, on disk or not, under a uri with no
// authority too.
void text_document_content_serves_the_held_text() {
  World own;
  own.build({{kA, "datatype D\nentity A { x : D }\n"},
             {"file:///w/a%23b%3Fc%25d.ws", "entity P { }\n"},
             {"untitled:Note.ws", "entity N { }\n"},
             {"x://host/library.ws", "entity L { }\n"}});
  const auto server = own.server();
  const auto content = [&](std::string_view file) {
    return call_tool(server, "text-document-content",
                     R"({"file":")" + std::string(file) + R"("})");
  };
  CHECK(content("untitled:Note.ws") == Answer{"entity N { }\n"});
  // One letter then an authority is a scheme; one letter then a path, a drive.
  CHECK(content("x://host/library.ws") == Answer{"entity L { }\n"});
  for (const std::string_view path : {"C:/w/a.ws", "C:\\w\\a.ws", "notes.ws"})
    CHECK(cursiv::toolFileUri(path).starts_with("file:"));
  CHECK(content(kA) == Answer{"datatype D\nentity A { x : D }\n"});
  CHECK(content("file:///w/a%23b%3Fc%25d.ws") == Answer{"entity P { }\n"});
  // Windows reads this path on the current drive, and forbids its `?`.
  if (std::filesystem::path::preferred_separator != '\\')
    CHECK(content("/w/a#b?c%d.ws") == Answer{"entity P { }\n"});
  CHECK(fails(content("file:///w/zzz.ws"), "'documents' tool"));
}

// A position is two numbers from 1 with no fractional part, however they are
// written.
void a_position_is_a_whole_number_from_one() {
  const auto server = world().server();
  const auto candidates = [&](std::string_view position) {
    return call_tool(
        server, "expected-at",
        R"({"file":"file:///w/a.ws",)" + std::string(position) + "}");
  };
  const Answer answer = candidates(R"("line":2,"column":16)");
  CHECK(says(answer, "D (DataType)"));
  CHECK(candidates(R"("line":2.0,"column":1.6e1)") == answer);
  for (const std::string_view position :
       {R"("line":1.5,"column":1)", R"("line":0.0,"column":1)",
        R"("line":1,"column":-1)", R"("line":1,"column":3e9)",
        R"("line":"1","column":1)"})
    CHECK(fails(candidates(position), "' must be "));
}

// A text validated against the workspace's own symbols, then removed without
// a trace.
void validate_links_against_the_workspace() {
  const auto server = world().server();
  CHECK(says(
      call_tool(server, "validate",
                R"({"text":"entity E { v : D }\n","languageId":"workspace"})"),
      "No diagnostics"));
  CHECK(says(call_tool(server, "symbols", R"({"query":"E"})"),
             "No symbols found."));
}

void validate_uses_the_explicit_language() {
  World own;
  own.addLanguage("requested", {".shared"}, "requested language checked");
  own.addLanguage("other", {".shared"}, "other language checked");
  const auto server = own.server();
  for (
      const std::string_view arguments :
      {R"({"text":"datatype D\n","languageId":"requested"})",
       R"({"text":"datatype D\n","languageId":"requested","file":"other.ws"})"}) {
    const Answer result = call_tool(server, "validate", arguments);
    CHECK(says(result, "requested language checked"));
    CHECK(!contains(result.text, "other language checked"));
    CHECK(own.shared.documents->all().empty());
  }
  CHECK(fails(
      call_tool(
          server, "validate",
          R"({"text":"datatype D\n","languageId":"missing","file":"valid.ws"})"),
      "no language is registered as 'missing'"));
  CHECK(own.shared.documents->all().empty());
}

void validate_accepts_an_extension_without_a_dot_or_no_mapping() {
  World own;
  own.addLanguage("bare-extension", {"raw"}, "bare extension checked");
  own.addLanguage("id-only", {}, "id-only language checked");
  const auto server = own.server();

  CHECK(says(
      call_tool(server, "validate",
                R"({"text":"datatype D\n","languageId":"bare-extension"})"),
      "bare extension checked"));
  CHECK(says(call_tool(server, "validate",
                       R"({"text":"datatype D\n","languageId":"id-only"})"),
             "id-only language checked"));
  CHECK(own.shared.documents->all().empty());
}

// The arguments of a call that validates `text` as the content of `file`.
std::string text_arguments(std::string_view text, std::string_view file) {
  return cursiv::JsonValue(
             cursiv::JsonValue::Object{{"text", text}, {"file", file}})
      .toJsonString();
}

void validate_discards_the_scratch_after_an_initial_build_failure() {
  World own;
  own.build({{kA, "datatype D\n"}, {kB, "entity B { y : D }\n"}});
  const auto declaration = own.shared.documents->getDocument(kA);
  const auto dependent = own.shared.documents->getDocument(kB);
  const auto* model =
      cursiv::ast_cast<ws::ast::Workspace>(dependent->parseResult.value);
  CHECK(model != nullptr && model->elements.size() == 1);
  if (model == nullptr || model->elements.size() != 1) return;
  const auto* entity = cursiv::ast_cast<ws::ast::Entity>(model->elements[0]);
  CHECK(entity != nullptr && entity->features.size() == 1);
  if (entity == nullptr || entity->features.size() != 1) return;
  const auto* target = entity->features[0]->type.get();
  CHECK(target != nullptr && target->getDocument() == declaration.get());

  bool thrown = false;
  const support::Listening listening(
      *own.shared.documentBuilder,
      {.buildPhase = [&](cursiv::DocumentState state, auto) {
        if (state == cursiv::DocumentState::IndexedContent &&
            !std::exchange(thrown, true))
          throw std::runtime_error("initial validation build failed");
      }});
  const auto server = own.server();
  const std::string arguments = text_arguments("datatype D\n", "failure.ws");
  CHECK(fails(call_tool(server, "validate", arguments),
              "initial validation build failed"));
  CHECK(own.shared.documents->all().size() == 2);
  CHECK(own.shared.documents->getDocument(kA) == declaration);
  CHECK(own.shared.documents->getDocument(kB) == dependent);
  CHECK(entity->features[0]->type.get() == target);
  CHECK(!dependent->hasLinkingErrors());

  CHECK(says(call_tool(server, "validate", arguments), "No diagnostics"));
  CHECK(own.shared.documents->all().size() == 2);
  CHECK(entity->features[0]->type.get() == target);
}

// The text stands where its file does: its own former declarations are gone,
// the documents that share its folder are there, and it is no duplicate of
// itself.
void validate_judges_the_text_in_place_of_its_document() {
  World own;
  own.addChecked("unique", [&](const cursiv::Document& document,
                               cursiv::ValidationAcceptor& accept,
                               const cursiv::CancellationToken&) {
    own.shared.documents->visit([&](const auto& other) {
      if (other.get() != &document &&
          other->textDocument().getText() == document.textDocument().getText())
        accept.diagnostic(cursiv::TextRange{0, 0},
                          cursiv::DiagnosticSeverity::Error,
                          "duplicate of " + other->uri);
    });
  });
  constexpr std::string_view kUnique = "file:///w/a.unique";
  constexpr std::string_view kText = "datatype P\nentity A { x : P }\n";
  own.build({{kUnique, kText}, {kB, "entity B { y : P }\n"}});
  const auto document = own.shared.documents->getDocument(kUnique);
  const auto server = own.server();

  const auto validated = [&](std::string_view text, std::string_view file) {
    return call_tool(server, "validate", text_arguments(text, file));
  };

  const Answer unchanged = validated(kText, kUnique);
  CHECK(says(unchanged, "No diagnostics") &&
        !contains(unchanged.text, "new file"));
  CHECK(says(validated("datatype Q\nentity A { x : P }\n", kUnique),
             "[error at 2:"));
  // A path that names no document is said to, so that a wrong one is seen.
  CHECK(says(validated("datatype N\n", "file:///w/new.unique"),
             "file:///w/new.unique is not in the workspace"));

  CHECK(own.shared.documents->all().size() == 2);
  CHECK(own.shared.documents->getDocument(kUnique) == document);
  CHECK(document->textDocument().getText() == kText);
  CHECK(!own.shared.documents->getDocument(kB)->hasLinkingErrors());
}

// However the call ends, answered, failed, cancelled, or cut as it puts the
// document back, the workspace is built and the document keeps its text,
// version, language and diagnostics.
void validate_sets_the_document_back(bool open) {
  // The dependent of the document stays linked to the text.
  constexpr std::string_view kTyped = "datatype Unsaved\ndatatype Q\n";
  World own;
  std::function<void()> during;
  own.addChecked("watched", [&](const cursiv::Document& document,
                                cursiv::ValidationAcceptor& accept,
                                const cursiv::CancellationToken& token) {
    if (document.textDocument().getText() != kTyped)
      accept.diagnostic(cursiv::TextRange{0, 0},
                        cursiv::DiagnosticSeverity::Warning, "watched");
    else if (during)
      std::exchange(during, {})();
    cursiv::throwIfCancelled(token);
  });
  // Its name tells another language, and its file holds another text.
  constexpr std::string_view kHeld = "file:///w/held.ws";
  constexpr std::string_view kDependent = "file:///w/dependent.watched";
  own.build(
      {{kHeld, "datatype P\n"}, {kDependent, "entity B { y : Unsaved }\n"}});
  const auto document = own.shared.documents->getDocument(kHeld);
  auto files = std::make_unique<cursiv::MemoryFileSystemProvider>();
  files->addFile(kHeld, "datatype Saved\n");
  own.shared.fileSystemProvider = std::move(files);
  own.shared.workspaceLock->write([&](const cursiv::CancellationToken& token) {
    own.shared.documentFactory->attachTextDocument(
        *document, cursiv::TextDocument::create(std::string(kHeld), "watched",
                                                7, "datatype Unsaved\n"));
    document->isOpen = true;
    own.shared.documentBuilder->update({&kHeld, 1}, {}, token);
    document->isOpen = open;
  });
  // Each hook that answers true has run, and runs no more.
  std::function<bool()> onLinked;
  std::function<bool(const cursiv::Document&)> onReset;
  const support::Listening listening(
      *own.shared.documentBuilder,
      {.buildPhase =
           [&](cursiv::DocumentState state, auto) {
             if (state == cursiv::DocumentState::Linked && onLinked &&
                 onLinked())
               onLinked = {};
           },
       .reset =
           [&](const cursiv::Document& reset, cursiv::DocumentState) {
             if (!onReset || !onReset(reset)) return;
             onReset = {};
             throw std::runtime_error("reset failed");
           }});
  const auto server = own.server();
  const auto validated = [&] {
    return call_tool(server, "validate", text_arguments(kTyped, kHeld));
  };
  const auto typed = [&] {
    return document->textDocument().getText() == kTyped;
  };
  const auto stands = [&] {
    CHECK(own.shared.documents->getDocument(kHeld) == document);
    CHECK(document->textDocument().getText() == "datatype Unsaved\n");
    CHECK(document->textDocument().version() == 7);
    CHECK(document->textDocument().languageId() == "watched");
    CHECK(document->language->languageMetaData.languageId == "watched");
    CHECK(document->isOpen == open);
    CHECK(own.shared.workspaceLock->publishedState() ==
          cursiv::DocumentState::Validated);
    const auto dependent = own.shared.documents->getDocument(kDependent);
    CHECK(!dependent->hasLinkingErrors());
    for (const auto& held : {document, dependent})
      CHECK(held->diagnostics.size() == 1 &&
            held->diagnostics.front().message == "watched");
  };

  CHECK(says(validated(), "No diagnostics"));
  stands();

  bool thrown = false;
  onLinked = [&]() -> bool {
    if (std::exchange(thrown, true)) return true;
    throw std::runtime_error("build failed");
  };
  CHECK(fails(validated(), "build failed"));
  stands();

  // The document and its dependent, as the text enters, then as it leaves.
  for (const bool leaves : {false, true})
    for (const std::string_view uri : {kHeld, kDependent}) {
      bool linked = !leaves;
      onLinked = [&] { return linked = true; };
      onReset = [&](const cursiv::Document& reset) {
        return linked && typed() == leaves && reset.uri == uri;
      };
      CHECK(fails(validated(), "reset failed"));
      CHECK(!onReset);
      stands();
    }

  // The build that follows is cut, by a write that builds nothing.
  onLinked = [&] {
    if (typed()) return false;
    own.shared.workspaceLock->cancelWrite();
    return true;
  };
  CHECK(says(validated(), "No diagnostics"));
  CHECK(!onLinked);
  stands();

  // A newer write stops the build, and the call starts again.
  during = [&] { own.shared.workspaceLock->cancelWrite(); };
  CHECK(says(validated(), "No diagnostics"));
  CHECK(!during);
  stands();

  std::stop_source request;
  during = [&] { request.request_stop(); };
  CHECK(!send_tool(server, "validate", text_arguments(kTyped, kHeld),
                   request.get_token()));
  CHECK(!during);
  stands();
}

void validate_reports_a_language_service_failure() {
  struct Broken final : cursiv::DocumentValidator {
    std::vector<cursiv::Diagnostic> validateDocument(
        const cursiv::Document&, const cursiv::CancellationToken&,
        const cursiv::ValidationOptions&) const override {
      throw std::runtime_error("test validator");
    }
  };
  World own;
  own.addLanguage("broken", {".broken"}, {}, {},
                  [](cursiv::CoreServices& language) {
                    language.documentValidator = std::make_unique<Broken>();
                  });
  own.build({{kA, "datatype D"}});
  CHECK(fails(call_tool(own.server(), "validate",
                        R"({"text":"datatype B","languageId":"broken"})"),
              "Validation failed: test validator"));
  CHECK(own.shared.documents->all().size() == 1);
}

void validate_reports_the_broken_text_and_pollutes_nothing() {
  const auto server = world().server();
  CHECK(says(call_tool(server, "validate",
                       text_arguments("entity E { v : Nope }\n", "gen#?%.ws")),
             "[error at 1:"));
  const Answer diagnostics = call_tool(server, "get-diagnostics", "{}");
  CHECK(contains(diagnostics.text, "b.ws"));
  CHECK(!contains(diagnostics.text, "scratch"));
  CHECK(fails(
      call_tool(server, "validate", R"({"text":"x","languageId":"nope"})"),
      "no language is registered as 'nope'"));
}

// The editor hears nothing of a text validated through its MCP tunnel: no
// diagnostic of the text, nor of a document it would break.
void validate_tells_the_editor_nothing() {
  ws::WorkspaceLanguage language = ws::create_lsp_services();
  support::RecordingClient client;
  auto& published = client.published;
  language.shared->languageClient = &client;
  (void)language.shared->languageServer->initialize({});
  support::build(*language.shared,
                 {{kA, "datatype D\n"},
                  {kB, "entity B { y : D }\nentity C { z : Missing }\n"}});
  CHECK(published.size() == 1);
  const cursiv::LspMcpService service(*language.shared, {"test-mcp", "0"});
  const auto server = service.createServer();
  for (const std::string_view file : {std::string_view("gen#?%.ws"), kA}) {
    published.clear();
    CHECK(says(call_tool(*server, "validate",
                         text_arguments("entity E { v : Nope }\n", file)),
               "[error at 1:"));
    for (const lsp::PublishDiagnosticsParams& params : published)
      CHECK(params.uri == kB && params.diagnostics.size() == 1);
  }
}

void languages_list_the_registry() {
  World own;
  own.addLanguage(
      "mute", {".mute"}, {}, {},
      [](cursiv::CoreServices& language) { language.grammarSource = nullptr; });
  CHECK(call_tool(own.server(), "languages", "{}") ==
        Answer{"workspace .ws  (grammar served)\n"
               "mute .mute  (no grammar served)\n"});
}

// `languageId` is required even with one language: the contract must read the
// same whatever the workspace holds.
void the_grammar_tool_serves_the_text() {
  const auto server = world().server();
  const Answer named =
      call_tool(server, "grammar", R"({"languageId":"workspace"})");
  const auto trimmed = [](std::string text) {
    while (text.ends_with('\n') || text.ends_with(' ')) text.pop_back();
    return text;
  };
  const std::string golden = trimmed(cursiv::test::readFile(
      std::string(CURSIV_WORKSPACE_GENERATED) + "/GRAMMAR.txt"));
  CHECK(!golden.empty() && !named.isError && trimmed(named.text) == golden);
  CHECK(fails(call_tool(server, "grammar", "{}"),
              "missing argument 'languageId'"));
  const Answer stranger =
      call_tool(server, "grammar", R"({"languageId":"nope"})");
  CHECK(fails(stranger, "no grammar is served for 'nope'"));
  CHECK(contains(stranger.text, "served: workspace"));
}

void the_rule_tool_answers_the_closure() {
  const auto server = world().server();
  const Answer closure = call_tool(
      server, "rule", R"({"name":"FeatureRule","languageId":"workspace"})");
  // Whole lines of `GRAMMAR.txt`, the rule asked for first.
  CHECK(!closure.isError);
  CHECK(closure.text.starts_with(
      "FeatureRule returns Feature: {Feature} (many?=\"many\"~)? "
      "name=ID ':' type=QualifiedName;\n"));
  CHECK(contains(closure.text, "\ndata QualifiedName: ID ('.' ID)*;"));
  const Answer missing =
      call_tool(server, "rule", R"({"name":"Nope","languageId":"workspace"})");
  CHECK(fails(missing, "no rule named 'Nope'"));
  CHECK(contains(missing.text, "EntityRule"));
}

void a_wrong_call_reports_inside_the_result() {
  const auto server = world().server();
  for (const auto& [tool, arguments, reason] :
       {std::tuple{"expected-at", "{}", "missing argument 'file'"},
        std::tuple{"validate", R"({"text":""})",
                   "'languageId' or 'file' picks the language"},
        std::tuple{"validate", R"({"text":"","file":"file:///w/notes.txt"})",
                   "no language answers for 'file:///w/notes.txt'"}})
    CHECK(fails(call_tool(server, tool, arguments), reason));
  CHECK(fails(call_tool(server, "expected-at", at("file:///w/nope.ws", 1, 1)),
              "not in the workspace"));
  CHECK(call_tool(server, "get-diagnostics", R"({"directory":false})").isError);
  CHECK(call_tool(server, "symbols", R"({"query":17})").isError);
  // A misspelt argument is no request for the whole workspace.
  for (const auto& [tool, arguments, accepted] :
       {std::tuple{"get-diagnostics", R"({"dir":"/w"})", "'directory'"},
        std::tuple{"symbols", R"({"name":"D"})", "'query'"},
        std::tuple{"documents", R"({"folder":"/w"})", "'directory'"},
        std::tuple{"languages", R"({"languageId":"x"})", "none"}}) {
    const Answer misspelt = call_tool(server, tool, arguments);
    CHECK(fails(misspelt, "unknown argument") &&
          misspelt.text.ends_with(accepted));
  }
  CHECK(call_tool(server, "validate",
                  R"({"text":"","file":"draft.ws","languageId":false})")
            .isError);
  CHECK(call_tool(server, "validate",
                  R"({"text":"","languageId":"workspace","file":null})")
            .isError);
}

// A tool whose read never happened says so, rather than answer an empty
// finding: a cancelled read, a document removed or set back just before it.
void a_tool_that_read_nothing_says_so() {
  World own;
  auto& lock =
      support::install<HookedLock>(own.shared.workspaceLock, own.shared);
  own.build({{kA, "datatype D\nentity A { x : D }\n"},
             {kB, "datatype E\n"},
             {kC, "datatype F\n"}});
  const auto server = own.server();
  const auto meanwhile = [&](std::function<void()> act) {
    lock.reads = 0;
    lock.before = [act = std::move(act)](int rank) {
      if (rank == 1) act();
    };
  };

  // A cancelled call answers nothing at all.
  const std::string position = at(kA, 2, 16);
  for (const auto& [tool, arguments] :
       {std::pair<std::string_view, std::string_view>{"expected-at", position},
        std::pair<std::string_view, std::string_view>{"get-diagnostics", "{}"},
        std::pair<std::string_view, std::string_view>{"symbols", "{}"},
        std::pair<std::string_view, std::string_view>{"documents", "{}"},
        std::pair<std::string_view, std::string_view>{
            "text-document-content", R"({"file":"file:///w/a.ws"})"}}) {
    std::stop_source request;
    meanwhile([&] { request.request_stop(); });
    CHECK(!send_tool(server, tool, arguments, request.get_token()));
  }

  meanwhile([&] {
    own.shared.workspaceLock->write(
        [&](const cursiv::CancellationToken& token) {
          const std::string_view gone[] = {kB};
          own.shared.documentBuilder->update({}, gone, token);
        });
  });
  CHECK(fails(call_tool(server, "expected-at", at(kB, 1, 10)),
              "not in the workspace"));

  meanwhile([&] {
    own.shared.workspaceLock->write([&](const cursiv::CancellationToken&) {
      own.shared.documentBuilder->resetToState(
          *own.shared.documents->getDocument(kC),
          cursiv::DocumentState::Changed);
    });
  });
  CHECK(call_tool(server, "expected-at", at(kC, 1, 10)).isError);
  lock.before = {};
}

// `references` reads every document's index, so it waits for the whole
// workspace: a document already indexed does not answer while another one
// that names it is still linking.
void references_wait_for_the_whole_workspace() {
  support::LspWorkspace own;
  auto& lock =
      support::install<HookedLock>(own.shared.workspaceLock, own.shared);
  (void)support::built(own.shared, {{std::string(kA), "datatype D\n"},
                                    {std::string(kB), "entity B { y : D }\n"}});
  std::atomic<bool> holding{false};
  std::atomic<bool> released{false};
  const auto set = [](std::atomic<bool>& flag) {
    flag = true;
    flag.notify_all();
  };
  const support::Listening hold(
      *own.shared.documentBuilder,
      {.documentPhase = [&](const cursiv::Document& document,
                            cursiv::DocumentState reached) {
        if (document.uri != kB || reached != cursiv::DocumentState::Linked)
          return;
        set(holding);
        released.wait(false);
      }});
  std::thread writer([&] {
    own.shared.workspaceLock->write(
        [&](const cursiv::CancellationToken& token) {
          const std::string_view changed[] = {kA, kB};
          own.shared.documentBuilder->update(changed, {}, token);
        });
  });
  holding.wait(false);
  // B is let go once the tool has read, or once it has waited a while: a
  // tool that awaited `a.ws` alone has read by then, with B unindexed.
  lock.reads = 0;
  lock.after = [&](int) { set(released); };
  std::thread release([&] {
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    set(released);
  });
  const cursiv::LspMcpService service(own.shared, {"test-mcp", "0"});
  const Answer answer =
      call_tool(*service.createServer(), "references", at(kA, 1, 10));
  release.join();
  writer.join();
  lock.after = {};
  CHECK(says(answer, "b.ws:1:"));
}

// Every category runs, not only those an edit runs: the verdict is whole.
void validate_runs_every_category() {
  World own;
  own.addChecked(
      "slowed",
      [](const cursiv::Document&, cursiv::ValidationAcceptor& accept,
         const cursiv::CancellationToken&) {
        accept.diagnostic(cursiv::TextRange{0, 0},
                          cursiv::DiagnosticSeverity::Warning,
                          "slow check ran");
      },
      cursiv::kSlow);
  CHECK(says(call_tool(own.server(), "validate",
                       R"({"text":"datatype D\n","languageId":"slowed"})"),
             "slow check ran"));
  CHECK(own.shared.documents->all().empty());
}

// A request that reads beside a build never reads the text: it waits, then
// finds the document as it was. Run on a built workspace and on one never
// built, which is built first.
void validate_shows_its_text_to_no_reader() {
  static constexpr std::string_view kText = "datatype Q\n";
  for (const bool built : {true, false}) {
    World own;
    if (built)
      own.build({{kA, "datatype P\n"}});
    else
      (void)own.add(kA, "datatype P\n");
    std::promise<std::string> validated;
    std::promise<void> answered;
    bool answeredInside = false;
    // Once the text has its verdict, the reader gets time to read it.
    const support::Listening watch(
        *own.shared.documentBuilder,
        {.documentPhase = [&](const cursiv::Document& document,
                              cursiv::DocumentState reached) {
          if (reached != cursiv::DocumentState::Validated ||
              document.textDocument().getText() != kText)
            return;
          validated.set_value(document.uri);
          answeredInside =
              answered.get_future().wait_for(std::chrono::milliseconds(50)) ==
              std::future_status::ready;
        }});

    std::string seen;
    std::thread reader([&] {
      auto text = validated.get_future();
      if (text.wait_for(std::chrono::seconds(5)) != std::future_status::ready)
        return;
      // As an editor request does, beside the build.
      const auto read = own.shared.workspaceLock->readAt(
          text.get(), cursiv::DocumentState::Parsed,
          [](const cursiv::Document& document) {
            return std::string(document.textDocument().getText());
          },
          cursiv::kNoCancel);
      CHECK(read.has_value());
      seen = read.value_or("");
      answered.set_value();
    });
    const Answer answer =
        call_tool(own.server(), "validate", text_arguments(kText, kA));
    reader.join();
    CHECK(says(answer, "No diagnostics"));
    CHECK(!answeredInside);
    CHECK(seen == "datatype P\n");
  }
}

// A cancelled request stops the text's own build where it stands, even when no
// newer write supersedes it, and still removes the text.
void validate_stops_when_its_request_is_cancelled() {
  World own;
  std::stop_source request;
  bool stopped = false;
  own.addChecked(
      "slowed",
      [&](const cursiv::Document&, cursiv::ValidationAcceptor&,
          const cursiv::CancellationToken& token) {
        // The client gives up while a long check runs; the check polls its
        // token.
        request.request_stop();
        const auto deadline =
            std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (!token.stop_requested() &&
               std::chrono::steady_clock::now() < deadline)
          std::this_thread::sleep_for(std::chrono::milliseconds(1));
        stopped = token.stop_requested();
        cursiv::throwIfCancelled(token);
      },
      cursiv::kSlow);
  own.build({{kA, "datatype D\n"}});
  CHECK(!send_tool(own.server(), "validate",
                   R"({"text":"datatype D\n","languageId":"slowed"})",
                   request.get_token()));
  CHECK(stopped);
  CHECK(own.shared.documents->all().size() == 1);
  CHECK(own.shared.workspaceLock->publishedState() ==
        cursiv::DocumentState::Validated);
}

// A cancelled call does not wait for the one ahead of it to end.
void validate_leaves_its_turn_when_cancelled() {
  World own;
  std::promise<void> entered;
  std::promise<void> left;
  bool leftInTime = false;
  own.addChecked(
      "slowed",
      [&](const cursiv::Document&, cursiv::ValidationAcceptor&,
          const cursiv::CancellationToken&) {
        entered.set_value();
        leftInTime = left.get_future().wait_for(std::chrono::seconds(5)) ==
                     std::future_status::ready;
      },
      cursiv::kSlow);
  const auto server = own.server();
  constexpr std::string_view kArguments =
      R"({"text":"datatype D\n","languageId":"slowed"})";
  std::thread first(
      [&] { CHECK(!call_tool(server, "validate", kArguments).isError); });
  entered.get_future().wait();
  std::stop_source request;
  std::thread client([&] {
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    request.request_stop();
  });
  CHECK(!send_tool(server, "validate", kArguments, request.get_token()));
  left.set_value();
  first.join();
  client.join();
  CHECK(leftInTime);
}

// Calls made at once answer in turn, each on its own text alone: none cancels
// the others' builds over and over, nor links against their texts. A call still
// running after a long while is stopped, and fails.
void validate_answers_calls_made_at_once() {
  World own;
  own.addChecked(
      "slowed",
      [](const cursiv::Document&, cursiv::ValidationAcceptor& accept,
         const cursiv::CancellationToken&) {
        // Long enough for another call to queue its write.
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
        accept.diagnostic(cursiv::TextRange{0, 0},
                          cursiv::DiagnosticSeverity::Warning,
                          "slow check ran");
      },
      cursiv::kSlow);
  own.build({{kA, "datatype D\n"}});
  const auto server = own.server();
  for (const std::size_t calls : {std::size_t{2}, std::size_t{4}}) {
    std::vector<std::stop_source> stops(calls);
    std::vector<Answer> answers(calls);
    std::promise<void> finished;
    std::thread watchdog([&] {
      if (finished.get_future().wait_for(std::chrono::seconds(10)) !=
          std::future_status::ready)
        for (std::stop_source& stop : stops) stop.request_stop();
    });
    std::vector<std::thread> callers;
    for (std::size_t i = 0; i < calls; ++i)
      callers.emplace_back([&, i] {
        // Each text needs the type the next one declares.
        const std::string text = "datatype T" + std::to_string(i) +
                                 "\nentity E { x : T" +
                                 std::to_string((i + 1) % calls) + " }\n";
        answers[i] =
            call_tool(server, "validate",
                      text_arguments(text, "t" + std::to_string(i) + ".slowed"),
                      stops[i].get_token());
      });
    for (std::thread& caller : callers) caller.join();
    finished.set_value();
    watchdog.join();
    for (const Answer& answer : answers)
      CHECK(says(answer, "slow check ran") &&
            contains(answer.text, "[error at 2:"));
    CHECK(own.shared.documents->all().size() == 1);
  }
}

// A write asked while the answer is listed sends the call round again, and a
// request stopped there answers that it was cancelled: never an empty verdict.
void validate_answers_whatever_stops_its_listing() {
  World own;
  // Run once, at the next unnamed walk of a scope: only the spelling fixes
  // walk one, once the text is built.
  std::function<void()> once;
  struct Stopping final : cursiv::ScopeProvider {
    std::unique_ptr<const cursiv::ScopeProvider> inner;
    std::function<void()>* once = nullptr;
    const cursiv::AstNodeDescription* getScopeEntry(
        const cursiv::ReferenceInfo& context,
        std::string_view name) const override {
      return inner->getScopeEntry(context, name);
    }
    bool visitScopeEntries(
        const cursiv::ReferenceInfo& context,
        cursiv::FunctionRef<bool(const cursiv::AstNodeDescription&)> visitor)
        const override {
      if (*once) std::exchange(*once, {})();
      return inner->visitScopeEntries(context, visitor);
    }
    bool visitScopeEntries(
        const cursiv::ReferenceInfo& context, std::string_view name,
        cursiv::FunctionRef<bool(const cursiv::AstNodeDescription&)> visitor)
        const override {
      return inner->visitScopeEntries(context, name, visitor);
    }
  };
  own.addLanguage("stopping", {".stopping"}, {}, {},
                  [&](cursiv::CoreServices& language) {
                    auto stopping = std::make_unique<Stopping>();
                    stopping->inner = std::move(language.scopeProvider);
                    stopping->once = &once;
                    language.scopeProvider = std::move(stopping);
                  });
  const auto server = own.server();
  constexpr std::string_view kMisspelt =
      R"({"text":"datatype String\nentity E { x : Strng }\n",)"
      R"("languageId":"stopping"})";
  once = [&] { own.shared.workspaceLock->cancelWrite(); };
  CHECK(says(call_tool(server, "validate", kMisspelt),
             "-- fix: Replace with 'String'"));
  CHECK(!once);
  std::stop_source request;
  once = [&] { request.request_stop(); };
  CHECK(!send_tool(server, "validate", kMisspelt, request.get_token()));
  CHECK(!once);
  CHECK(own.shared.documents->all().empty());
}

// A document keeps the language it was opened with: a tool answers under a
// uri no extension routes.
void a_tool_reads_the_language_the_document_was_opened_with() {
  World own;
  constexpr std::string_view kBare = "file:///w/bare";
  own.shared.workspaceLock->write([&](const cursiv::CancellationToken& token) {
    own.shared.documents->addDocument(
        own.shared.documentFactory->fromTextDocument(
            cursiv::TextDocument::create(std::string(kBare), "workspace", 0,
                                         "datatype D\nentity A { x : D }\n"),
            token));
    const std::string_view changed[] = {kBare};
    own.shared.documentBuilder->update(changed, {}, token);
  });
  CHECK(says(call_tool(own.server(), "expected-at", at(kBare, 2, 16)),
             "D (DataType)"));
}

// A description built by hand has no record: its document is named, a
// position is not.
void symbols_name_a_symbol_without_a_record() {
  World own;
  own.addLanguage(
      "synthetic", {".syn"}, {}, {}, [](cursiv::CoreServices& language) {
        struct Synthetic final : cursiv::DefaultScopeComputation {
          using DefaultScopeComputation::DefaultScopeComputation;
          [[nodiscard]] std::vector<cursiv::AstNodeDescription>
          collectExportedSymbols(
              const cursiv::Document& document,
              const cursiv::CancellationToken& token) const override {
            auto exported = DefaultScopeComputation::collectExportedSymbols(
                document, token);
            exported.push_back(
                {.name = "Synthetic", .documentId = document.id});
            return exported;
          }
        };
        language.scopeComputation = std::make_unique<Synthetic>(language);
      });
  own.build({{"file:///w/s.syn", "datatype D\n"}});
  CHECK(call_tool(own.server(), "symbols", R"({"query":"Synthetic"})") ==
        Answer{"Synthetic  file:///w/s.syn\n"});
}

// Every reference site the position admits is read, each through the class
// the grammar names for it, as a completion reads them.
void expected_at_reads_every_site_through_its_own_class() {
  // The candidates behind `before`, in a text of one line.
  const auto candidates = [](std::string_view text, std::string_view before) {
    constexpr std::string_view kText = "file:///w/a.caret";
    World own;
    own.addLanguage("caret", {".caret"}, {}, kCaret);
    own.build({{kText, text}});
    return call_tool(own.server(), "expected-at",
                     at(kText, 1, text.find(before) + before.size() + 1));
  };
  const Answer either =
      candidates("fn f() { alpha a; beta b; either  }", "either ");
  CHECK(says(either, "fills 'alpha', to:\n  a (Alpha)\n"));
  CHECK(says(either, "fills 'beta', to:\n  b (Beta)\n"));
  CHECK(says(candidates("fn f() { either  }", "either "),
             "fills 'alpha', to:\n  nothing in scope\n"));
  const Answer tie =
      candidates("fn f() { alpha a; beta b; nest a { tie  } }", "tie ");
  CHECK(says(tie, "b (Beta)") && !contains(tie.text, "a (Alpha)"));

  // A word is answered from its own node wherever the caret stands in it, as
  // completion answers it.
  constexpr std::string_view kWord =
      "fn f() { alpha a; nest a { beta c; } 'xy; }";
  const Answer atEnd = candidates(kWord, "'xy");
  CHECK(says(atEnd, "a (Alpha)") && !contains(atEnd.text, "c (Beta)"));
  for (const std::string_view inside : {"'x", "'", "} "})
    CHECK(candidates(kWord, inside) == atEnd);
}

// A linker that fails as the text is removed fails the call and keeps the text
// in the store; the next validation of the same file still answers.
void validate_answers_after_a_removal_that_failed() {
  World own;
  bool armed = false;
  own.addLanguage(
      "fragile", {".fragile"}, {}, {}, [&](cursiv::CoreServices& language) {
        struct Fragile final : cursiv::DefaultLinker {
          Fragile(const cursiv::CoreServices& services, const bool& armed)
              : DefaultLinker(services), _armed(armed) {}
          void unlink(cursiv::Document& document) const override {
            if (_armed) throw std::runtime_error("unlink failed");
            DefaultLinker::unlink(document);
          }
          const bool& _armed;
        };
        language.linker = std::make_unique<Fragile>(language, armed);
      });
  // A broken link is repaired, and so let go of, by every removal.
  own.build({{"file:///w/b.fragile", "entity B { y : Missing }\n"}});
  const auto server = own.server();
  armed = true;
  const std::string arguments = text_arguments("datatype D\n", "kept.ws");
  CHECK(fails(call_tool(server, "validate", arguments), "unlink failed"));
  armed = false;
  CHECK(own.shared.documents->all().size() == 2);
  CHECK(says(call_tool(server, "validate", arguments), "No diagnostics"));
}

}  // namespace

int main() {
  diagnostics_report_the_broken_documents_only();
  diagnostics_tell_a_clean_folder_from_an_unknown_one();
  diagnostics_count_the_documents_not_validated();
  diagnostics_are_cut_past_a_count();
  diagnostics_name_their_fixes();
  diagnostics_spell_one_budget_per_answer();
  symbols_list_the_exported_names();
  expected_at_names_the_member_being_filled();
  expected_at_answers_in_place_of_the_word_typed();
  expected_at_answers_in_place_of_the_whole_name_of_a_reference();
  expected_at_offers_nothing_inside_a_comment();
  expected_at_spells_the_words_of_a_terminal();
  expected_at_cuts_a_long_scope();
  documents_list_the_store();
  documents_are_cut_past_a_count();
  text_document_content_serves_the_held_text();
  a_position_is_a_whole_number_from_one();
  validate_links_against_the_workspace();
  validate_uses_the_explicit_language();
  validate_accepts_an_extension_without_a_dot_or_no_mapping();
  validate_discards_the_scratch_after_an_initial_build_failure();
  validate_judges_the_text_in_place_of_its_document();
  for (const bool open : {true, false}) validate_sets_the_document_back(open);
  validate_reports_a_language_service_failure();
  validate_reports_the_broken_text_and_pollutes_nothing();
  validate_tells_the_editor_nothing();
  languages_list_the_registry();
  the_grammar_tool_serves_the_text();
  the_rule_tool_answers_the_closure();
  a_wrong_call_reports_inside_the_result();
  a_tool_that_read_nothing_says_so();
  validate_runs_every_category();
  validate_stops_when_its_request_is_cancelled();
  references_wait_for_the_whole_workspace();
  validate_shows_its_text_to_no_reader();
  validate_leaves_its_turn_when_cancelled();
  validate_answers_calls_made_at_once();
  validate_answers_whatever_stops_its_listing();
  a_tool_reads_the_language_the_document_was_opened_with();
  symbols_name_a_symbol_without_a_record();
  expected_at_reads_every_site_through_its_own_class();
  validate_answers_after_a_removal_that_failed();
  return cursiv::test::report("DefaultMcpService_test");
}
