#include <atomic>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <initializer_list>
#include <iomanip>
#include <iostream>
#include <locale>
#include <memory>
#include <span>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "cursiv/Check.hpp"
#include "cursiv/cli.hpp"
#include "cursiv/observability/ObservabilitySink.hpp"
#include "cursiv/parser/Parser.hpp"
#include "cursiv/services/CoreServices.hpp"
#include "cursiv/syntax-tree/Cst.hpp"
#include "cursiv/syntax-tree/ParseResult.hpp"
#include "cursiv/text/TextOffset.hpp"
#include "cursiv/utils/UriUtils.hpp"
#include "cursiv/validation/Diagnostic.hpp"
#include "cursiv/workspace/DefaultDocumentFactory.hpp"
#include "cursiv/workspace/DefaultWorkspaceManager.hpp"
#include "cursiv/workspace/DocumentFactory.hpp"
#include "cursiv/workspace/Documents.hpp"
#include "cursiv/workspace/EmptyFileSystemProvider.hpp"
#include "cursiv/workspace/FileSystemProvider.hpp"
#include "cursiv/workspace/LocalFileSystemProvider.hpp"
#include "cursiv/workspace/MemoryFileSystemProvider.hpp"
#include "support/World.hpp"
#include "ws/generated/Workspace/Module.hpp"

namespace {

// What a parse leaves: only the tree when the AST construction fails, nothing
// when the entry rule does not complete.
enum class Kept { All, Tree, Nothing };

struct CountingParser final : cursiv::Parser {
  std::unique_ptr<cursiv::Parser> parser =
      ws::generated::Workspace::createParser();
  // Counted on the workspace's worker threads as well.
  mutable std::atomic<int> calls = 0;
  mutable std::atomic<int> grammarQueries = 0;
  Kept kept = Kept::All;
  const cursiv::Grammar& getGrammar() const noexcept override {
    ++grammarQueries;
    return parser->getGrammar();
  }
  cursiv::ParseResult parse(
      std::string_view text,
      const cursiv::CancellationToken& token) const override {
    ++calls;
    if (kept == Kept::Nothing) return cursiv::ParseResult(cursiv::Cst(text));
    cursiv::ParseResult result = parser->parse(text, token);
    if (kept == Kept::Tree) result.value = nullptr;
    return result;
  }
};

CountingParser& register_workspace(cursiv::SharedCoreServices& shared,
                                   std::string id = "workspace") {
  auto parser = std::make_unique<CountingParser>();
  auto& counter = *parser;
  (void)support::add_language<cursiv::CoreServices>(
      shared, {std::move(id), {".ws"}, {"CustomName"}}, std::move(parser),
      ws::generated::Workspace::createAstReflection());
  return counter;
}

// `argv` points into `values`: the arguments are never copied.
struct Arguments {
  std::vector<std::string> values;
  std::vector<char*> argv;
  Arguments(std::initializer_list<std::string> args) : values(args) {
    for (auto& value : values) argv.push_back(value.data());
  }
  Arguments(const Arguments&) = delete;
  Arguments& operator=(const Arguments&) = delete;
  int argc() const { return static_cast<int>(argv.size()); }
};

struct Capture {
  std::ostringstream out, err;
  std::streambuf* oldOut = std::cout.rdbuf(out.rdbuf());
  std::streambuf* oldErr = std::cerr.rdbuf(err.rdbuf());
  ~Capture() {
    std::cout.rdbuf(oldOut);
    std::cerr.rdbuf(oldErr);
  }
};

struct Scratch {
  const std::filesystem::path root =
      std::filesystem::path(CURSIV_TEST_SCRATCH_DIR) / "cursiv cli # % lane";
  Scratch() {
    std::filesystem::remove_all(root);
    std::filesystem::create_directories(root / "sub");
    std::ofstream(root / "types.ws") << "datatype String\n";
    std::ofstream(root / "sub" / "main.ws") << "entity A { x : String }\n";
  }
  ~Scratch() {
    std::error_code ignored;
    std::filesystem::remove_all(root, ignored);
  }
  // A file of its own, holding exactly `text`.
  [[nodiscard]] std::string file(std::string_view text) const {
    const std::filesystem::path path = root / "text.ws";
    std::ofstream(path, std::ios::binary)
        .write(text.data(), static_cast<std::streamsize>(text.size()));
    return path.string();
  }
};

// What one run of the command line answered and printed.
struct Run {
  int status = 0;
  std::string out;
  std::string err;
};

Run run_on(cursiv::SharedCoreServices& shared, Arguments& args,
           Kept kept = Kept::All) {
  Capture capture;
  const int status = cursiv::runCommand([&] {
    return cursiv::detail::run_cli_on(
        args.argc(), args.argv.data(),
        [kept](auto& world) {
          register_workspace(world).kept = kept;
          return true;
        },
        shared);
  });
  return {status, capture.out.str(), capture.err.str()};
}

Run run(Arguments&& args, Kept kept = Kept::All) {
  cursiv::SharedCoreServices shared;
  return run_on(shared, args, kept);
}

void help_wins_even_over_invalid_arguments() {
  Arguments helps[] = {Arguments{"cli", "--unknown", "--help"},
                       Arguments{"cli", "--help", "--root"},
                       Arguments{"cli", "a.ws", "b.ws", "-h"},
                       Arguments{"cli", "--root", "--help"}};
  for (Arguments& args : helps) {
    const Run answer = run(std::move(args));
    CHECK(answer.status == cursiv::kClean);
    CHECK(answer.out.starts_with("usage: cli "));
    CHECK(answer.out.find("CustomName") != std::string::npos);
  }
  Arguments misuses[] = {Arguments{"cli"}, Arguments{"cli", "--root"},
                         Arguments{"cli", "a.ws", "b.ws"},
                         Arguments{"cli", "--root", "", "a.ws"},
                         Arguments{"cli", "", "a.ws"}};
  for (Arguments& args : misuses) {
    const Run answer = run(std::move(args));
    CHECK(answer.status == cursiv::kUsage);
    CHECK(answer.out.empty() && answer.err.starts_with("usage: cli "));
  }
  // Every flag at once: the folder is scanned first, so the reference
  // resolves, and the JSON wins over the text dump.
  const Scratch files;
  const Run answer =
      run({"cli", "--dump", "--json", "--root", files.root.string(),
           (files.root / "sub" / "main.ws").string()});
  CHECK(answer.status == cursiv::kClean);
  CHECK(answer.out.starts_with("{\"element\":"));
}

void diagnostics_use_byte_columns_and_all_line_terminators() {
  cursiv::Document document(cursiv::TextDocument::create(
      "file:///a.ws", "workspace", 0, "éx\rfoo\r\nbar\n"));
  document.diagnostics = {
      {.range = {9, 9}, .message = "third", .source = {}},
      {.range = {2, 3}, .message = "first", .source = {}},
      {.range = {4, 4}, .message = "second", .source = {}},
      {.range = {4, 4}, .message = "same range", .source = {}},
      {.range = {13, 13}, .message = "eof", .source = {}}};
  std::ostringstream out;
  cursiv::printDiagnostics(document, "a.ws", out);
  CHECK(out.str() ==
        "a.ws:1:3: error: first\n"
        "a.ws:2:1: error: second\n"
        "a.ws:2:1: error: same range\n"
        "a.ws:3:1: error: third\n"
        "a.ws:4:1: error: eof\n");
  CHECK(document.diagnostics.front().message == "third");
}

void diagnostics_print_their_severity_source_and_code() {
  using enum cursiv::DiagnosticSeverity;
  using Code = cursiv::DiagnosticCode;
  cursiv::Document document(
      cursiv::TextDocument::create("file:///a.ws", "workspace", 0, "abcd"));
  document.diagnostics = {
      {.range = {0, 1},
       .severity = Error,
       .message = "first",
       .source = "ws",
       .code = Code("unused")},
      {.range = {1, 2},
       .severity = Warning,
       .message = "second",
       .source = "ws",
       .code = Code(std::int64_t{42})},
      {.range = {2, 3},
       .severity = Information,
       .message = "third",
       .source = {},
       .code = Code(std::int64_t{7})},
      {.range = {3, 4}, .severity = Hint, .message = "fourth", .source = "ws"}};
  std::ostringstream out;
  cursiv::printDiagnostics(document, "a.ws", out);
  CHECK(out.str() ==
        "a.ws:1:1: error: first [ws:unused]\n"
        "a.ws:1:2: warning: second [ws:42]\n"
        "a.ws:1:3: note: third [7]\n"
        "a.ws:1:4: hint: fourth [ws]\n");
}

// A failed AST construction still leaves the parser's tree for inspection.
void json_keeps_a_cst_without_an_ast() {
  const Scratch files;
  const std::string path = files.file("datatype String");
  const Run expected = run({"cli", "--json", path});
  const Run json = run({"cli", "--json", path}, Kept::Tree);
  const Run text = run({"cli", "--dump", path}, Kept::Tree);
  CHECK(json.out == expected.out);
  CHECK(text.out.find("datatype") != std::string::npos);
}

void a_document_without_a_tree_says_so() {
  const Scratch files;
  const std::string path = files.file("datatype String");
  const Run text = run({"cli", "--dump", path}, Kept::Nothing);
  const Run json = run({"cli", "--json", path}, Kept::Nothing);
  CHECK(text.status == cursiv::kDiagnostics);
  CHECK(text.out == "(no tree: the entry rule did not complete)\n");
  CHECK(json.out == "null\n");
}

struct GroupedNumbers final : std::numpunct<char> {
  char do_thousands_sep() const override { return ','; }
  std::string do_grouping() const override { return "\3"; }
};

void json_ignores_stream_number_formatting() {
  const Scratch files;
  const std::string path = files.file("datatype " + std::string(1200, 'a'));
  const Run expected = run({"cli", "--json", path});
  const std::locale locale = std::cout.getloc();
  const auto before = std::cout.flags();
  std::cout.imbue(std::locale(std::locale::classic(), new GroupedNumbers));
  std::cout << std::hex << std::showbase;
  const auto flags = std::cout.flags();
  const Run actual = run({"cli", "--json", path});
  CHECK(std::cout.flags() == flags);
  std::cout.imbue(locale);
  std::cout.flags(before);
  CHECK(actual.out.find("1209") != std::string::npos);
  CHECK(actual.out == expected.out);
}

// A node is named by the AST class it built: the grammar has no name for the
// record of a rule that builds a node. Where a node spans its whole parent,
// the two share a record, and the parent's class is shown.
void the_dump_names_the_ast_classes() {
  struct Case {
    std::string_view source, dump, json;
  };
  const Scratch files;
  for (
      const Case& c :
      {Case{
           "datatype A datatype B",
           "Workspace [0..21)\n"
           "  DataType [0..10)\n"
           "     [0..8) 'datatype'\n"
           "    ID [9..10) 'A'\n"
           "  DataType [11..21)\n"
           "     [11..19) 'datatype'\n"
           "    ID [20..21) 'B'\n",
           R"({"element":"","type":"Workspace","begin":0,"end":21,"children":[)"
           R"({"element":"","type":"DataType","begin":0,"end":10,"children":[)"
           R"({"element":"","begin":0,"end":8,"text":"datatype"},)"
           R"({"element":"ID","begin":9,"end":10,"text":"A"}]},)"
           R"({"element":"","type":"DataType","begin":11,"end":21,"children":[)"
           R"({"element":"","begin":11,"end":19,"text":"datatype"},)"
           R"({"element":"ID","begin":20,"end":21,"text":"B"}]}]})"
           "\n"},
       // A hidden comment, and a brace a repair skips.
       Case{
           "datatype /* n */ A }",
           "Workspace [0..20)\n"
           "   [0..8) 'datatype'\n"
           "  ML_COMMENT [9..16) hidden '/* n */'\n"
           "  ID [17..18) 'A'\n"
           "   [19..20) recovered '}'\n",
           R"({"element":"","type":"Workspace","begin":0,"end":20,"children":[)"
           R"({"element":"","begin":0,"end":8,"text":"datatype"},)"
           R"({"element":"ML_COMMENT","begin":9,"end":16,"hidden":true,)"
           R"("text":"/* n */"},)"
           R"({"element":"ID","begin":17,"end":18,"text":"A"},)"
           R"({"element":"","begin":19,"end":20,"recovered":true,"text":"}"}]})"
           "\n"}}) {
    const std::string path = files.file(c.source);
    CHECK(run({"cli", "--dump", path}).out == c.dump);
    CHECK(run({"cli", "--json", path}).out == c.json);
  }
}

void text_dump_escapes_control_bytes() {
  const Scratch files;
  const Run dump = run(
      {"cli", "--dump",
       files.file(std::string("datatype /* ") + '\0' + '\x1b' + " */ String")});
  CHECK(dump.out.find("\\000\\033") != std::string::npos);
  CHECK(dump.out.find('\0') == std::string::npos);
  CHECK(dump.out.find('\x1b') == std::string::npos);
}

void text_dump_cuts_between_characters() {
  const Scratch files;
  // The comment's sixtieth byte is the first of `é`.
  const std::string comment = "/*" + std::string(57, 'a') + "\xc3\xa9*/";
  const Run dump =
      run({"cli", "--dump", files.file("datatype " + comment + " String")});
  CHECK(dump.out.find("'/*" + std::string(57, 'a') + "'...") !=
        std::string::npos);
  CHECK(dump.out.find('\xc3') == std::string::npos);
}

void json_replaces_invalid_utf8_without_changing_the_document() {
  const Scratch files;
  const std::pair<std::string, std::string> cases[] = {
      {"é€😀", "é€😀"},
      {std::string("\xff"), "�"},
      {std::string("\xc0\xaf"), "��"},
      {std::string("\xed\xa0\x80"), "���"},
      {std::string("\xf4\x90\x80\x80"), "����"},
      {std::string("\xe1\x80") + "x", "�x"},
      {std::string("\xf0\x9f\x98"), "�"},
      {std::string("\x80\xe0\x9f\x80"), "����"}};
  for (const auto& [bytes, escaped] : cases) {
    const std::string source = "datatype /*" + bytes + "*/ String";
    cursiv::SharedCoreServices shared;
    Arguments args{"cli", "--json", files.file(source)};
    const Run json = run_on(shared, args);
    CHECK(json.out.find("\"text\":\"/*" + escaped + "*/\"") !=
          std::string::npos);
    const auto documents = shared.documents->all();
    CHECK(documents.size() == 1);
    if (documents.size() != 1) continue;
    CHECK(documents[0]->textDocument().getText() == source);
    CHECK(documents[0]->parseResult.cst().text() == source);
  }
}

void root_documents_are_reused_and_references_resolve() {
  Scratch files;
  cursiv::SharedCoreServices shared;
  cursiv::installDefaultSharedCoreServices(shared);
  shared.fileSystemProvider =
      std::make_unique<cursiv::LocalFileSystemProvider>();
  auto& parser = register_workspace(shared);
  cursiv::initializeRoot(files.root.string(), shared);
  CHECK(parser.calls == 2);
  auto& document = cursiv::buildDocumentFromPath(
      (files.root / "sub" / "main.ws").string(), shared);
  CHECK(parser.calls == 2);
  CHECK(shared.documents->all().size() == 2);
  CHECK(document.diagnostics.empty());
  CHECK(document.state.load() == cursiv::DocumentState::Validated);
  auto* ast = document.parseResult.value;
  auto& again = cursiv::buildDocumentFromPath(
      (files.root / "sub" / ".." / "sub" / "main.ws").string(), shared);
  CHECK(&again == &document && again.parseResult.value == ast);
  CHECK(parser.calls == 2);
}

void a_file_under_a_name_past_ascii_builds() {
  Scratch files;
  const std::filesystem::path folder =
      files.root / std::filesystem::path(u8"caf\u00e9");
  std::filesystem::create_directories(folder);
  std::ofstream(folder / "a.ws") << "datatype A\n";
  cursiv::SharedCoreServices shared;
  cursiv::installDefaultSharedCoreServices(shared);
  shared.fileSystemProvider =
      std::make_unique<cursiv::LocalFileSystemProvider>();
  register_workspace(shared);
  // The narrow form, as a command line hands the path over.
  const auto& document =
      cursiv::buildDocumentFromPath((folder / "a.ws").string(), shared);
  CHECK(document.uri.ends_with("/caf%C3%A9/a.ws"));
  CHECK(document.diagnostics.empty());
}

void a_built_in_library_needs_no_folder() {
  struct LibraryManager final : cursiv::DefaultWorkspaceManager {
    using DefaultWorkspaceManager::DefaultWorkspaceManager;

   protected:
    void loadAdditionalDocuments(
        std::span<const cursiv::WorkspaceFolder>,
        cursiv::FunctionRef<void(std::string_view, std::string)> add) override {
      add("builtin:/library.ws", "datatype Text\n");
    }
  };
  const Scratch files;
  cursiv::SharedCoreServices shared;
  shared.workspaceManager = std::make_unique<LibraryManager>(shared);
  Arguments args{"cli", files.file("entity A { x : Text }\n")};
  const Run answer = run_on(shared, args);
  CHECK(answer.status == cursiv::kClean);
  CHECK(shared.documents->all().size() == 2);
}

void read_failures_are_usage_errors() {
  Scratch files;
  cursiv::SharedCoreServices shared;
  // Simulates a read refused after a successful stat, without permissions or
  // a race with a real file's removal.
  shared.fileSystemProvider =
      std::make_unique<cursiv::EmptyFileSystemProvider>();
  Arguments args{"cli", (files.root / "types.ws").string()};
  const Run answer = run_on(shared, args);
  CHECK(answer.status == cursiv::kUsage);
  CHECK(answer.out.empty());
  CHECK(!answer.err.empty());
}

void an_unusable_path_is_a_usage_error_that_names_it() {
  const auto refuses = [](Arguments&& args, std::string_view message) {
    const Run answer = run(std::move(args));
    CHECK(answer.status == cursiv::kUsage && answer.out.empty());
    CHECK(answer.err.find(message) != std::string::npos);
  };
  const Scratch files;
  const std::string types = (files.root / "types.ws").string();
  refuses({"cli", "--root", types, types}, "types.ws is not a directory");
  const std::filesystem::path notes = files.root / "notes.txt";
  std::ofstream(notes) << "datatype String\n";
  refuses({"cli", notes.string()}, "notes.txt: no language claims this file");
  // Only the length is set, where the file system can: no byte is written.
  const std::string large = files.file("");
  std::error_code unsupported;
  std::filesystem::resize_file(large, std::uintmax_t{cursiv::kMaxDocument} + 1,
                               unsupported);
  if (!unsupported) refuses({"cli", large}, "text.ws' is too large to read");
}

// An unreadable subfolder is reported and skipped. An unreadable root or source
// file stops the command, which could otherwise write an incomplete result.
void only_an_unreadable_subfolder_is_skipped() {
  struct Files final : cursiv::MemoryFileSystemProvider {
    std::string locked;
    void check(std::string_view uri) const {
      if (uri == locked) throw cursiv::FileSystemError("locked");
    }
    std::string readFile(std::string_view uri) const override {
      check(uri);
      return MemoryFileSystemProvider::readFile(uri);
    }
    std::vector<cursiv::FileSystemNode> readDirectory(
        std::string_view uri) const override {
      check(uri);
      return MemoryFileSystemProvider::readDirectory(uri);
    }
  };
  const Scratch scratch;
  const std::string root = cursiv::pathToFileUri(scratch.root.string());
  struct Library final : cursiv::DefaultWorkspaceManager {
    using DefaultWorkspaceManager::DefaultWorkspaceManager;
  };
  const auto run = [&](const std::string& locked) {
    cursiv::SharedCoreServices shared;
    shared.workspaceManager = std::make_unique<Library>(shared);
    auto files = std::make_unique<Files>();
    files->addFile(root + "/types.ws", "datatype String\n");
    files->addFile(root + "/sub/main.ws", "entity A { x : String }\n");
    files->locked = locked;
    shared.fileSystemProvider = std::move(files);
    const auto& log = support::capture_observations(shared);
    Arguments args{"cli", "--root", scratch.root.string(),
                   (scratch.root / "types.ws").string()};
    return std::pair{run_on(shared, args), log.seen};
  };

  const auto [clean, seen] = run(root + "/sub");
  CHECK(clean.status == cursiv::kClean);
  CHECK(seen.size() == 1 &&
        seen[0].code == cursiv::ObservationCode::WorkspaceDirectoryReadFailed &&
        seen[0].uri == root + "/sub" && seen[0].message == "locked");
  for (const std::string& locked : {root, root + "/sub/main.ws"}) {
    const Run stopped = run(locked).first;
    CHECK(stopped.status == cursiv::kUsage && stopped.out.empty());
    CHECK(stopped.err.find("locked") != std::string::npos);
  }
}

void the_factory_selects_the_grammar_used_for_reporting() {
  struct Factory final : cursiv::DefaultDocumentFactory {
    using DefaultDocumentFactory::DefaultDocumentFactory;
    const cursiv::CoreServices& servicesFor(std::string_view uri,
                                            std::string_view) const override {
      return shared.serviceRegistry->getServices(uri, "workspace");
    }
  };
  Scratch files;
  cursiv::SharedCoreServices shared;
  shared.documentFactory = std::make_unique<Factory>(shared);
  CountingParser *selected = nullptr, *byExtension = nullptr;
  Arguments args{"cli", "--json", (files.root / "types.ws").string()};
  Capture capture;
  const int status = cursiv::runCommand([&] {
    return cursiv::detail::run_cli_on(
        args.argc(), args.argv.data(),
        [&](auto& world) {
          selected = &register_workspace(world);
          byExtension = &register_workspace(world, "alternate");
          selected->grammarQueries = byExtension->grammarQueries = 0;
          return true;
        },
        shared);
  });
  CHECK(status == cursiv::kClean);
  CHECK(selected != nullptr && selected->grammarQueries > 0);
  CHECK(byExtension != nullptr && byExtension->grammarQueries == 0);
  CHECK(capture.out.str().starts_with("{\"element\":"));
  std::ofstream(files.root / "CustomName") << "datatype Number";
  CHECK(cursiv::buildDocumentFromPath((files.root / "CustomName").string(),
                                      shared)
            .language->languageMetaData.languageId == "workspace");
}

void file_commands_use_the_common_arguments_and_workspace() {
  const Scratch files;
  const auto execute = +[](const cursiv::Document& doc, std::string_view path,
                           std::optional<std::string_view> destination) {
    CHECK(doc.diagnostics.empty());
    CHECK(path.ends_with("main.ws"));
    CHECK(destination == "output");
    return 17;
  };
  const auto invoke = [&](Arguments&& args) {
    Capture capture;
    const int status =
        cursiv::runCli(args.argc(), args.argv.data(),
                       [](auto& world) { register_workspace(world); },
                       {{.name = "generate",
                         .run = execute,
                         .acceptsDestination = true,
                         .loadSiblings = true}});
    return Run{status, capture.out.str(), capture.err.str()};
  };
  const auto path = (files.root / "sub/main.ws").string();
  CHECK(invoke({"cli", "generate", "-d", "output", "-r", files.root.string(),
                "--", path})
            .status == 17);
  CHECK(invoke({"cli", "generate", path, "--destination", "output", "--root",
                files.root.string()})
            .status == 17);
  CHECK(invoke({"cli", "--help"}).out.find("cli generate") !=
        std::string::npos);
  CHECK(invoke({"cli", "generate", "--help"})
            .out.starts_with("usage: cli generate"));
  CHECK(invoke({"cli", "generate"}).err.starts_with("usage: cli generate"));
  CHECK(invoke({"cli", "generate", path, "-d"}).status == cursiv::kUsage);
  CHECK(invoke({"cli", "generate", "--", "--help"}).status == cursiv::kUsage);
}

void workspace_constructor_errors_are_fatal() {
  struct Throwing : cursiv::SharedCoreServices {
    Throwing() { throw std::runtime_error("workspace unavailable"); }
  };
  Capture capture;
  CHECK(cursiv::runCli<Throwing>(0, nullptr, {}) == cursiv::kFatal);
  CHECK(capture.err.str() == "fatal: workspace unavailable\n");
}

void failed_output_is_not_a_successful_command() {
  struct FailedFlush final : std::stringbuf {
    int sync() override { return -1; }
  };
  Scratch files;
  Arguments lines[] = {
      Arguments{"cli", "--help"},
      Arguments{"cli", "--json", (files.root / "types.ws").string()}};
  for (Arguments& args : lines) {
    cursiv::SharedCoreServices shared;
    Capture capture;
    FailedFlush output;
    std::cout.rdbuf(&output);
    const int status = cursiv::runCommand([&] {
      return cursiv::detail::run_cli_on(
          args.argc(), args.argv.data(),
          [](auto& world) {
            register_workspace(world);
            return true;
          },
          shared);
    });
    std::cout.rdbuf(capture.out.rdbuf());
    CHECK(status == cursiv::kFatal);
    CHECK(capture.err.str().find("fatal:") != std::string::npos);
  }
}

// A language's own command answers with the verdict's exit codes: its own
// answer, misuse, or a fatal error -- a failed write among them.
void a_command_answers_like_the_verdict() {
  {
    Capture capture;
    CHECK(cursiv::runCommand([] {
            std::cout << "generated";
            return cursiv::kDiagnostics;
          }) == cursiv::kDiagnostics);
    CHECK(capture.out.str() == "generated");
    CHECK(capture.err.str().empty());
  }
  {
    Capture capture;
    CHECK(cursiv::runCommand([]() -> int {
            throw cursiv::UsageError("x.req is not a regular file");
          }) == cursiv::kUsage);
    CHECK(capture.err.str() == "x.req is not a regular file\n");
  }
  {
    Capture capture;
    CHECK(cursiv::runCommand([]() -> int {
            throw std::runtime_error("cannot create the directory");
          }) == cursiv::kFatal);
    CHECK(capture.err.str() == "fatal: cannot create the directory\n");
  }
  {
    // A command may throw what no standard type names.
    Capture capture;
    CHECK(cursiv::runCommand([]() -> int { throw 42; }) == cursiv::kFatal);
    CHECK(capture.err.str() == "fatal: an unknown exception\n");
  }
  {
    struct FailedFlush final : std::stringbuf {
      int sync() override { return -1; }
    };
    Capture capture;
    FailedFlush output;
    std::cout.rdbuf(&output);
    const int status = cursiv::runCommand([] {
      std::cout << "generated";
      return cursiv::kClean;
    });
    std::cout.rdbuf(capture.out.rdbuf());
    CHECK(status == cursiv::kFatal);
    CHECK(capture.err.str().starts_with("fatal: cannot write CLI output"));
  }
  {
    struct Refusing : std::streambuf {};
    Capture capture;
    Refusing stream;
    std::cerr.rdbuf(&stream);
    CHECK(cursiv::runCommand([] {
            std::cerr << "document error";
            return cursiv::kDiagnostics;
          }) == cursiv::kFatal);
    std::cerr.rdbuf(capture.err.rdbuf());
  }
  {
    // A stderr that throws when it cannot write still leaves the code.
    struct Refusing final : std::streambuf {};
    Capture capture;
    Refusing refusing;
    std::cerr.rdbuf(&refusing);
    std::cerr.exceptions(std::ios::badbit);
    const std::function<int()> commands[] = {
        []() -> int { throw cursiv::UsageError("misuse"); },
        []() -> int { throw std::runtime_error("broken"); },
        []() -> int { throw 42; }};
    std::vector<int> statuses;
    for (const auto& command : commands) {
      std::cerr.clear();
      try {
        statuses.push_back(cursiv::runCommand(command));
      } catch (...) {
        statuses.push_back(-1);
      }
    }
    std::cerr.exceptions(std::ios::goodbit);
    std::cerr.clear();
    CHECK(statuses ==
          std::vector<int>({cursiv::kUsage, cursiv::kFatal, cursiv::kFatal}));
  }
}

}  // namespace

int main() {
  help_wins_even_over_invalid_arguments();
  diagnostics_use_byte_columns_and_all_line_terminators();
  diagnostics_print_their_severity_source_and_code();
  json_keeps_a_cst_without_an_ast();
  a_document_without_a_tree_says_so();
  json_ignores_stream_number_formatting();
  the_dump_names_the_ast_classes();
  text_dump_escapes_control_bytes();
  text_dump_cuts_between_characters();
  json_replaces_invalid_utf8_without_changing_the_document();
  root_documents_are_reused_and_references_resolve();
  a_file_under_a_name_past_ascii_builds();
  a_built_in_library_needs_no_folder();
  read_failures_are_usage_errors();
  an_unusable_path_is_a_usage_error_that_names_it();
  only_an_unreadable_subfolder_is_skipped();
  the_factory_selects_the_grammar_used_for_reporting();
  file_commands_use_the_common_arguments_and_workspace();
  workspace_constructor_errors_are_fatal();
  failed_output_is_not_a_successful_command();
  a_command_answers_like_the_verdict();
  return cursiv::test::report("cli_utils");
}
