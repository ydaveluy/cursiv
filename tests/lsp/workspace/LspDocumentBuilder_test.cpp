// Two languages configured differently: a keystroke in one relinks a document
// of the other, which is revalidated with its own language's categories.

#include <atomic>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

#include "cursiv/Check.hpp"
#include "cursiv/runtime/LanguageServer.hpp"
#include "cursiv/services/CoreServices.hpp"
#include "cursiv/services/ExecuteCommandHandler.hpp"
#include "cursiv/services/LspServices.hpp"
#include "cursiv/services/SharedLspServices.hpp"
#include "cursiv/text/TextRange.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/utils/JsonValue.hpp"
#include "cursiv/validation/Diagnostic.hpp"
#include "cursiv/validation/ValidationAcceptor.hpp"
#include "cursiv/validation/ValidationCategory.hpp"
#include "cursiv/validation/ValidationRegistry.hpp"
#include "cursiv/workspace/ConfigurationProvider.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/Documents.hpp"
#include "support/Editor.hpp"
#include "support/World.hpp"
#include "ws/generated/Workspace/Module.hpp"
namespace {

constexpr std::string_view kA = "file:///w/a.wsa";
constexpr std::string_view kB = "file:///w/b.wsb";

struct World : support::World<cursiv::SharedLspServices> {
  // How many times language b's slow pass ran.
  std::atomic<int> slowRuns{0};

  World() {
    add("wsa", ".wsa");
    add("wsb", ".wsb", [this](cursiv::ValidationRegistry& registry) {
      registry.registerAfterDocument(
          [this](const cursiv::Document&, cursiv::ValidationAcceptor& accept,
                 const cursiv::CancellationToken&) {
            ++slowRuns;
            accept.diagnostic(cursiv::TextRange{0, 0},
                              cursiv::DiagnosticSeverity::Warning,
                              "slow check");
          },
          &cursiv::kSlow);
    });
    shared.configurationProvider->updateConfiguration(
        {.settings = cursiv::JsonValue::parse(
             R"({"wsa": {"validation": {"categories": ["built-in", "fast"]}},
            "wsb": {"validation": {"categories": ["built-in", "fast", "slow"]}}})")});
    (void)shared.languageServer->initialize({});
    shared.languageServer->initialized();
  }

  void add(
      std::string id, std::string extension,
      const std::function<void(cursiv::ValidationRegistry&)>& checks = {}) {
    (void)support::add_language<cursiv::LspServices>(
        shared, {id, {extension}, {}}, ws::generated::Workspace::createParser(),
        ws::generated::Workspace::createAstReflection(),
        [&](cursiv::LspServices& language) {
          if (checks) checks(*language.validationRegistry);
        });
  }

  [[nodiscard]] bool warned(std::string_view uri) const {
    for (const cursiv::Diagnostic& d :
         shared.documents->getDocument(uri)->diagnostics)
      if (d.message == "slow check") return true;
    return false;
  }
};

void a_relinked_document_keeps_its_own_languages_validation() {
  World world;
  support::open(*world.shared.languageServer, kA, "wsa", "datatype T\n");
  support::open(*world.shared.languageServer, kB, "wsb",
                "entity B { x : T }\n");
  CHECK(world.warned(kB));
  const int before = world.slowRuns;
  support::change(*world.shared.languageServer, kA, 2,
                  "datatype T\ndatatype U\n");
  CHECK(world.slowRuns > before);
  CHECK(world.warned(kB));
  CHECK(!world.warned(kA));
}

// A setting that names no category leaves the checks that keep up with typing.
void a_setting_that_names_no_category_is_not_one() {
  for (const std::string_view validation :
       {"[]", "null", "false", R"(["slwo"])", R"({"categories":[]})",
        R"({"level":1})"}) {
    World world;
    world.shared.configurationProvider->updateConfiguration(
        {.settings = cursiv::JsonValue::parse(R"({"wsb":{"validation":)" +
                                              std::string(validation) + "}}")});
    support::open(*world.shared.languageServer, kB, "wsb", "datatype T\n");
    CHECK(world.slowRuns == 0 && !world.warned(kB));
  }
}

}  // namespace

int main() {
  cursiv::test::countExpectations();
  a_relinked_document_keeps_its_own_languages_validation();
  a_setting_that_names_no_category_is_not_one();
  return cursiv::test::report("LspDocumentBuilder_test");
}
