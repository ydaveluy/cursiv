// What one language's container must hold, and when it is complete.

#include "cursiv/services/CoreServices.hpp"

#include <memory>
#include <string>
#include <string_view>

#include "cursiv/Check.hpp"
#include "cursiv/references/DefaultNameProvider.hpp"
#include "cursiv/references/DefaultScopeComputation.hpp"
#include "cursiv/services/CoreLanguage.hpp"
#include "cursiv/services/CoreServicesFor.hpp"
#include "cursiv/services/SharedCoreServices.hpp"
#include "cursiv/services/SharedLspServices.hpp"
#include "cursiv/workspace/EmptyFileSystemProvider.hpp"
#include "cursiv/workspace/FileSystemProvider.hpp"
#include "ws/generated/Workspace/Module.hpp"
namespace {

cursiv::LanguageMetaData meta() { return {"workspace", {".ws"}, {}}; }

cursiv::SharedCoreServices shared;

void a_fresh_container_misses_its_metadata_first() {
  const cursiv::CoreServices s(shared);
  CHECK(s.firstMissingService() == "languageMetaData");
  CHECK(s.parser == nullptr);
  CHECK(s.languageMetaData.languageId.empty());
}

void what_is_written_is_no_longer_missing() {
  cursiv::CoreServices s(shared);
  s.languageMetaData = meta();
  CHECK(s.languageMetaData.languageId == "workspace");
  // The metadata is in, so the next hole is the one after it.
  CHECK(s.firstMissingService() == "parser");
  s.parser = ws::generated::Workspace::createParser();
  CHECK(s.firstMissingService() == "astReflection");
  s.astReflection = ws::generated::Workspace::createAstReflection();
  CHECK(s.firstMissingService() == "nameProvider");
  s.nameProvider = std::make_unique<cursiv::DefaultNameProvider>(s);
  CHECK(s.firstMissingService() == "referenceDescriptionProvider");

  // A module that pre-installed a service keeps it: the defaults fill holes,
  // they do not replace.
  s.scopeComputation = std::make_unique<cursiv::DefaultScopeComputation>(s);
  const cursiv::ScopeComputation* const mine = s.scopeComputation.get();

  // What no grammar decides is filled in one call.
  cursiv::installDefaultCoreServices(s);
  CHECK(s.firstMissingService().empty());
  CHECK(s.referenceDescriptionProvider != nullptr);
  CHECK(s.scopeComputation.get() == mine);
}

// The container's parser answers like the engine.
void the_container_s_parser_is_the_engine() {
  cursiv::CoreServices s(shared);
  s.languageMetaData = meta();
  s.parser = ws::generated::Workspace::createParser();

  const cursiv::ParseResult r =
      s.parser->parse("datatype String\n", cursiv::kNoCancel);
  CHECK(static_cast<bool>(r));
  CHECK(&s.shared() == &shared);
}

struct Derived final : cursiv::CoreServicesFor<cursiv::SharedCoreServices> {
  using CoreServicesFor::CoreServicesFor;
};

// A container deriving two views of one language still holds exactly one
// `CoreServices`.
struct FacadeA : virtual cursiv::CoreServices {
  explicit FacadeA(cursiv::SharedCoreServices& sharedServices)
      : cursiv::CoreServices(sharedServices) {}
};
struct FacadeB : virtual cursiv::CoreServices {
  explicit FacadeB(cursiv::SharedCoreServices& sharedServices)
      : cursiv::CoreServices(sharedServices) {}
};
struct Both final : FacadeA, FacadeB {
  explicit Both(cursiv::SharedCoreServices& sharedServices)
      : FacadeA(sharedServices), FacadeB(sharedServices) {}
};

void the_diamond_holds_one_container() {
  Both s(shared);
  s.languageMetaData = meta();
  cursiv::CoreServices& a = static_cast<FacadeA&>(s);
  cursiv::CoreServices& b = static_cast<FacadeB&>(s);
  CHECK(&a == &b);
  a.parser = ws::generated::Workspace::createParser();
  CHECK(b.parser != nullptr);
}

// The first hole reported is the first slot declared: the order is part of the
// API.
void the_shared_container_reports_in_declaration_order() {
  cursiv::SharedCoreServices bare;
  CHECK(bare.firstMissingService() == "observabilitySink");
}

// The registry holds the shared container by its core type, and still sees the
// services the LSP one requires.
void the_lsp_container_adds_its_required_services() {
  cursiv::SharedLspServices lsp;
  const cursiv::SharedCoreServices& core = lsp;
  CHECK(core.firstMissingService() == "observabilitySink");
  cursiv::installDefaultSharedCoreServices(lsp);
  CHECK(core.firstMissingService() == "workspaceSymbolProvider");
  cursiv::installDefaultSharedLspServices(lsp);
  CHECK(core.firstMissingService().empty());
}

// Fill-if-empty holds on the shared side too.
void a_preinstalled_shared_service_is_kept() {
  cursiv::SharedCoreServices s;
  s.fileSystemProvider = std::make_unique<cursiv::EmptyFileSystemProvider>();
  const cursiv::FileSystemProvider* const mine = s.fileSystemProvider.get();
  cursiv::installDefaultSharedCoreServices(s);
  CHECK(s.firstMissingService().empty());
  CHECK(s.fileSystemProvider.get() == mine);
}

}  // namespace

int main() {
  a_fresh_container_misses_its_metadata_first();
  what_is_written_is_no_longer_missing();
  the_container_s_parser_is_the_engine();
  the_diamond_holds_one_container();
  the_shared_container_reports_in_declaration_order();
  the_lsp_container_adds_its_required_services();
  a_preinstalled_shared_service_is_kept();
  return cursiv::test::report("CoreServices_test");
}
