// The validation pass: dispatch, categories and hooks, the acceptor checks
// report through, and the sentence a repair is said in.

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <memory>
#include <optional>
#include <random>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "cursiv/Check.hpp"
#include "cursiv/execution/TaskScheduler.hpp"
#include "cursiv/grammar/Grammar.hpp"
#include "cursiv/observability/ObservabilitySink.hpp"
#include "cursiv/parser/DefaultParserErrorMessageProvider.hpp"
#include "cursiv/parser/Parser.hpp"
#include "cursiv/references/DefaultScopeProvider.hpp"
#include "cursiv/references/ScopeProvider.hpp"
#include "cursiv/services/CoreLanguage.hpp"
#include "cursiv/services/CoreServices.hpp"
#include "cursiv/services/SharedCoreServices.hpp"
#include "cursiv/syntax-tree/AstNode.hpp"
#include "cursiv/syntax-tree/Cst.hpp"
#include "cursiv/syntax-tree/CstBuilder.hpp"
#include "cursiv/syntax-tree/CstNode.hpp"
#include "cursiv/syntax-tree/CstUtils.hpp"
#include "cursiv/syntax-tree/DefaultAstReflection.hpp"
#include "cursiv/syntax-tree/ParseDiagnostic.hpp"
#include "cursiv/syntax-tree/ParseResult.hpp"
#include "cursiv/syntax-tree/ReferenceInfo.hpp"
#include "cursiv/text/TextRange.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/utils/FunctionRef.hpp"
#include "cursiv/utils/JsonValue.hpp"
#include "cursiv/validation/DefaultCodeActionProtocol.hpp"
#include "cursiv/validation/DefaultDocumentValidator.hpp"
#include "cursiv/validation/DefaultValidationRegistry.hpp"
#include "cursiv/validation/Diagnostic.hpp"
#include "cursiv/validation/DocumentValidator.hpp"
#include "cursiv/validation/SpellingActions.hpp"
#include "cursiv/validation/ValidateSingleNodeOptions.hpp"
#include "cursiv/validation/ValidationAcceptor.hpp"
#include "cursiv/validation/ValidationCategory.hpp"
#include "cursiv/validation/ValidationRegistry.hpp"
#include "cursiv/workspace/AstNodeDescription.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/DocumentBuilder.hpp"
#include "cursiv/workspace/DocumentFactory.hpp"
#include "cursiv/workspace/Documents.hpp"
#include "cursiv/workspace/MemoryFileSystemProvider.hpp"
#include "cursiv/workspace/TextDocument.hpp"
#include "repairmsg/generated/MessageG/Module.hpp"
#include "repairmsg/generated/MessageG/Table.hpp"
#include "support/Throws.hpp"
#include "support/WorkspaceWorld.hpp"
#include "workspace/core/CoreServices.hpp"
#include "workspace/core/ast.hpp"
#include "workspace/generated/Workspace/Module.hpp"
#include "workspace/generated/Workspace/Table.hpp"

// The validation pass: which checks run (filing, categories, `kBuiltIn`
// reserved), the document hooks, what a crashing check costs, and the
// built-in half end to end.
namespace document_validator {

namespace {
#if defined(__wasi__) && !defined(_REENTRANT)
constexpr std::size_t kWorkerCounts[] = {0};
#else
constexpr std::size_t kWorkerCounts[] = {0, 1, 4};
#endif

// The container-owned instance every registration binds by address.
struct TestValidator {
  mutable int typeFamily = 0;
  mutable int exactType = 0;
  mutable int everyNode = 0;
  mutable std::vector<std::string> events;

  void onType(const ws::ast::Type&, cursiv::ValidationAcceptor&) const {
    ++typeFamily;
  }
  void onExactType(const ws::ast::Type&, cursiv::ValidationAcceptor&) const {
    ++exactType;
  }
  void onEveryNode(const cursiv::AstNode&, cursiv::ValidationAcceptor&) const {
    ++everyNode;
  }
  void onEntity(const ws::ast::Entity& entity,
                cursiv::ValidationAcceptor& accept) const {
    events.emplace_back("entity");
    accept.warning(entity, "entity seen")
        .property<&ws::ast::AbstractElement::name>();
  }
  void onEntityKeyword(const ws::ast::Entity& entity,
                       cursiv::ValidationAcceptor& accept) const {
    accept.hint(entity, "keyword seen").keyword("entity");
  }
  void onFeature(const ws::ast::Feature& feature,
                 cursiv::ValidationAcceptor& accept) const {
    accept.information(feature, "feature seen");
  }
  // Equal positions straddle the two sorted runs.
  void onEntityUnordered(const ws::ast::Entity&,
                         cursiv::ValidationAcceptor& accept) const {
    accept.warning(cursiv::TextRange{10, 11}, "first");
    accept.warning(cursiv::TextRange{30, 31}, "last");
    accept.warning(cursiv::TextRange{10, 11}, "second");
    accept.warning(cursiv::TextRange{20, 21}, "third");
  }
  void onDataTypeCrash(const ws::ast::DataType&,
                       cursiv::ValidationAcceptor&) const {
    throw std::runtime_error("check crashed");
  }
};

// A language that narrows the walk: what it refuses on the entity, and what
// it refuses under it. Everything else keeps the default.
struct SelectiveValidator final : cursiv::DefaultDocumentValidator {
  using cursiv::DefaultDocumentValidator::DefaultDocumentValidator;

  bool skipEntity = false;
  bool skipUnderEntity = false;
  bool skipUnderPackage = false;
  mutable std::atomic<std::size_t> optionsAsked{0};
  cursiv::CancellationTokenSource* cancelOnOptions = nullptr;

 protected:
  [[nodiscard]] NodeFilter nodeFilter(
      const cursiv::ValidationOptions&) const override {
    return
        [this](
            const cursiv::AstNode& node) -> cursiv::ValidateSingleNodeOptions {
          ++optionsAsked;
          if (cancelOnOptions != nullptr) cancelOnOptions->request_stop();
          if (skipUnderPackage &&
              cursiv::ast_cast<ws::ast::PackageDeclaration>(&node))
            return {.validateChildren = false};
          if (!cursiv::ast_cast<ws::ast::Entity>(&node)) return {};
          return {.validateNode = !skipEntity,
                  .validateChildren = !skipUnderEntity};
        };
  }
};

// The validator outlives the registry that holds it by address: declared
// first, destroyed last.
struct World {
  TestValidator validator;
  cursiv::SharedCoreServices shared;
  support::CaptureSink* sink = nullptr;
  cursiv::CoreServices* language = nullptr;
  cursiv::ValidationRegistry* registry = nullptr;

  World() {
    cursiv::installDefaultSharedCoreServices(shared);
    sink = &support::capture_observations(shared);
    language = &support::add_workspace<cursiv::CoreServices>(shared);
    registry = language->validationRegistry.get();
  }

  cursiv::Document* add(const std::string& uri, std::string text) const {
    return support::add(shared, uri, std::move(text));
  }

  cursiv::Document* build(const std::string& uri, std::string text,
                          const cursiv::BuildOptions& options = {}) const {
    cursiv::Document* const document = add(uri, std::move(text));
    cursiv::Document* const set[] = {document};
    shared.documentBuilder->build(set, cursiv::kNoCancel, options);
    return document;
  }

  std::vector<cursiv::Diagnostic> validate(
      const cursiv::Document& document,
      const cursiv::ValidationOptions& options = {}) const {
    std::vector<cursiv::Diagnostic> diagnostics;
    language->documentValidator->validateDocument(document, diagnostics,
                                                  cursiv::kNoCancel, options);
    return diagnostics;
  }
};

const cursiv::Diagnostic* find_code(
    const std::vector<cursiv::Diagnostic>& diagnostics, std::string_view code) {
  for (const cursiv::Diagnostic& d : diagnostics)
    if (cursiv::dataCode(d) == code) return &d;
  return nullptr;
}

const cursiv::Diagnostic* find_message(
    const std::vector<cursiv::Diagnostic>& diagnostics,
    std::string_view message) {
  for (const cursiv::Diagnostic& d : diagnostics)
    if (d.message == message) return &d;
  return nullptr;
}

constexpr std::string_view kSource =
    "datatype String\nentity A { x : String }\n";

// A check filed over a base runs for the family; the exact filing over the
// same base runs for no node, because no node is the abstract base. The
// AstNode filing is every node.
void dispatch_follows_the_family_and_exact_stays_exact() {
  World world;
  world.registry->registerChecks<&TestValidator::onType>(world.validator);
  world.registry->registerExactChecks<&TestValidator::onExactType>(
      world.validator);
  world.registry->registerChecks<&TestValidator::onEveryNode>(world.validator);
  // Built without the validating phase, so the direct pass below is the only
  // one that ran and the counters count once.
  const cursiv::Document* const document = world.build(
      "file:///a.ws", std::string(kSource), cursiv::BuildOptions{false, {}});
  (void)world.validate(*document);
  CHECK(world.validator.typeFamily == 2);  // the DataType and the Entity
  CHECK(world.validator.exactType == 0);
  CHECK(world.validator.everyNode == 4);  // root, two types, one feature
}

void a_custom_registry_receives_each_method_in_order() {
  struct Registry final : cursiv::DefaultValidationRegistry {
    using DefaultValidationRegistry::DefaultValidationRegistry;
    std::vector<cursiv::ValidationCheckRegistration> checks;

    void registerCheck(cursiv::ValidationCheckRegistration check,
                       const cursiv::ValidationCategory* category) override {
      CHECK(category == &cursiv::kSlow);
      checks.push_back(std::move(check));
    }
  };
  struct Checks : TestValidator {
    mutable cursiv::CancellationToken received;
    void interruptible(const ws::ast::Entity&, cursiv::ValidationAcceptor&,
                       const cursiv::CancellationToken& token) const noexcept {
      received = token;
    }
  };
  const Checks validator;
  World world;
  Registry registry(*world.language);
  cursiv::ValidationRegistry& api = registry;
  api.registerChecks<&Checks::onType, &Checks::interruptible>(validator,
                                                              &cursiv::kSlow);
  api.registerExactChecks<&Checks::onExactType>(validator, &cursiv::kSlow);
  CHECK(registry.checks.size() == 3);
  if (registry.checks.size() != 3) return;
  const auto* type = &cursiv::kAstTypeTag<ws::ast::Type>;
  CHECK(registry.checks[0].target == type && !registry.checks[0].exactTypeOnly);
  CHECK(registry.checks[1].target == &cursiv::kAstTypeTag<ws::ast::Entity>);
  CHECK(registry.checks[2].target == type && registry.checks[2].exactTypeOnly);

  const auto discard = [](cursiv::Diagnostic&&) {};
  const auto* doc = world.add("file:///a.ws", "");
  cursiv::ValidationAcceptor accept(discard, *doc, "test");
  cursiv::CancellationTokenSource source;
  ws::ast::Entity entity;
  registry.checks[1].check(entity, accept, source.get_token());
  CHECK(validator.received == source.get_token());
}

void an_unknown_check_target_is_refused() {
  struct Foreign : cursiv::AstNode {};
  World world;
  const cursiv::ValidationCategory category{"foreign"};
  for (bool exact : {false, true}) {
    CHECK(support::throws<cursiv::ValidationRegistrationError>([&] {
      world.registry->registerCheck(
          {&cursiv::kAstTypeTag<Foreign>, exact,
           [](const cursiv::AstNode&, cursiv::ValidationAcceptor&,
              const cursiv::CancellationToken&) {}},
          &category);
    }));
    CHECK(world.registry->checkCount() == 0);
    for (const auto* registered : world.registry->categories())
      CHECK(registered != &category);
  }
}

// A check over a family of thousands of types, spread at random so their hash
// slots collide, files in time linear in the family and runs on every member
// and nowhere else.
void a_wide_family_files_in_linear_time() {
  static constexpr std::size_t kTypes = 2000;
  static constexpr std::size_t kGap = 512;
  struct Wide final : cursiv::DefaultAstReflection {
    std::allocator<cursiv::AstTypeTag> memory;
    cursiv::AstTypeTag* pool = memory.allocate(kTypes * kGap);
    std::vector<const cursiv::AstTypeTag*> family;
    Wide() : DefaultAstReflection(*ws::generated::Workspace::kAst.meta) {
      std::minstd_rand random;
      for (std::size_t i = 0; i < kTypes; ++i)
        family.push_back(std::construct_at(pool + i * kGap + random() % kGap));
    }
    Wide(const Wide&) = delete;
    Wide& operator=(const Wide&) = delete;
    ~Wide() override { memory.deallocate(pool, kTypes * kGap); }
    [[nodiscard]] std::span<const cursiv::AstTypeTag* const> getAllSubTypes(
        const cursiv::AstTypeTag* type) const noexcept override {
      return type == family.front()
                 ? std::span<const cursiv::AstTypeTag* const>(family)
                 : DefaultAstReflection::getAllSubTypes(type);
    }
  };
  World world;
  const cursiv::Document* const document = world.add("file:///a.ws", "");
  auto reflection = std::make_unique<Wide>();
  const std::vector<const cursiv::AstTypeTag*>& family = reflection->family;
  world.language->astReflection = std::move(reflection);
  cursiv::DefaultValidationRegistry registry(*world.language);
  std::size_t ran = 0;
  const auto begin = std::chrono::steady_clock::now();
  registry.registerCheck(
      {.target = family.front(),
       .check = [&ran](const cursiv::AstNode&, cursiv::ValidationAcceptor&,
                       const cursiv::CancellationToken&) { ++ran; }},
      &cursiv::kFast);
  CHECK(std::chrono::steady_clock::now() - begin < std::chrono::seconds(1));

  const auto discard = [](cursiv::Diagnostic&&) {};
  cursiv::ValidationAcceptor accept(discard, *document, "test");
  cursiv::AstNode node;
  for (const cursiv::AstTypeTag* const tag : family) {
    node.type = tag;
    cursiv::AstNode* row[] = {&node};
    registry.runChecks(row, accept, {}, cursiv::kNoCancel);
  }
  node.type = &cursiv::kAstTypeTag<ws::ast::Entity>;
  cursiv::AstNode* row[] = {&node};
  registry.runChecks(row, accept, {}, cursiv::kNoCancel);
  CHECK(ran == family.size());
}

// The node hook is the second filter, after the categories: a node it refuses
// is checked nowhere, and a node it refuses to enter takes its whole subtree
// out -- the entity holds the one feature of this text.
void the_node_hook_takes_a_node_or_its_subtree_out() {
  const auto count = [](bool skipEntity, bool skipUnderEntity) {
    World world;
    auto validator = std::make_unique<SelectiveValidator>(*world.language);
    validator->skipEntity = skipEntity;
    validator->skipUnderEntity = skipUnderEntity;
    world.language->documentValidator = std::move(validator);
    world.registry->registerChecks<&TestValidator::onEveryNode>(
        world.validator);
    const cursiv::Document* const document = world.build(
        "file:///a.ws", std::string(kSource), cursiv::BuildOptions{false, {}});
    (void)world.validate(*document);
    return world.validator.everyNode;
  };

  CHECK(count(false, false) == 4);  // root, two types, one feature
  CHECK(count(true, false) == 3);   // the entity itself is out
  CHECK(count(false, true) == 3);   // the feature under it is out
  CHECK(count(true, true) == 2);    // both
}

// The categories name who runs: `kFast` alone skips the slow check and the
// built-in half, `kBuiltIn` alone runs only that half, empty runs everything.
void a_category_names_who_runs() {
  World world;
  world.registry->registerChecks<&TestValidator::onEntity>(world.validator,
                                                           &cursiv::kFast);
  world.registry->registerChecks<&TestValidator::onFeature>(world.validator,
                                                            &cursiv::kSlow);
  const cursiv::Document* const document =
      world.build("file:///a.ws", "datatype String\nentity A { x : Broken }\n");

  const cursiv::ValidationCategory* const fastOnly[] = {&cursiv::kFast};
  std::vector<cursiv::Diagnostic> diagnostics =
      world.validate(*document, {.categories = fastOnly});
  CHECK(find_message(diagnostics, "entity seen") != nullptr);
  CHECK(find_message(diagnostics, "feature seen") == nullptr);
  CHECK(find_code(diagnostics, cursiv::kLinkingError) == nullptr);  // gated too

  const cursiv::ValidationCategory* const repeated[] = {&cursiv::kFast,
                                                        &cursiv::kFast};
  diagnostics = world.validate(*document, {.categories = repeated});
  CHECK(diagnostics.size() == 1);
  CHECK(find_message(diagnostics, "entity seen") != nullptr);

  const cursiv::ValidationCategory* const both[] = {&cursiv::kSlow,
                                                    &cursiv::kFast};
  diagnostics = world.validate(*document, {.categories = both});
  CHECK(diagnostics.size() == 2);
  CHECK(find_message(diagnostics, "entity seen") != nullptr);
  CHECK(find_message(diagnostics, "feature seen") != nullptr);
  CHECK(find_code(diagnostics, cursiv::kLinkingError) == nullptr);

  const cursiv::ValidationCategory* const slowOnly[] = {&cursiv::kSlow};
  diagnostics = world.validate(*document, {.categories = slowOnly});
  CHECK(find_message(diagnostics, "entity seen") == nullptr);
  CHECK(find_message(diagnostics, "feature seen") != nullptr);

  const cursiv::ValidationCategory* const builtInOnly[] = {&cursiv::kBuiltIn};
  diagnostics = world.validate(*document, {.categories = builtInOnly});
  CHECK(find_message(diagnostics, "entity seen") == nullptr);
  CHECK(find_code(diagnostics, cursiv::kLinkingError) != nullptr);

  diagnostics = world.validate(*document);
  CHECK(find_message(diagnostics, "entity seen") != nullptr);
  CHECK(find_message(diagnostics, "feature seen") != nullptr);
  CHECK(find_code(diagnostics, cursiv::kLinkingError) != nullptr);

  // What was filed is what is listed, and never the reserved name.
  const std::span<const cursiv::ValidationCategory* const> listed =
      world.registry->categories();
  CHECK(std::ranges::find(listed, &cursiv::kFast) != listed.end());
  CHECK(std::ranges::find(listed, &cursiv::kSlow) != listed.end());
  CHECK(std::ranges::find(listed, &cursiv::kBuiltIn) == listed.end());
}

void absent_categories_skip_the_node_walk() {
  World world;
  auto validator = std::make_unique<SelectiveValidator>(*world.language);
  const auto* measured = validator.get();
  world.language->documentValidator = std::move(validator);
  world.registry->registerChecks<&TestValidator::onEveryNode>(world.validator,
                                                              &cursiv::kSlow);
  const auto* document = world.build("file:///a.ws", std::string(kSource),
                                     cursiv::BuildOptions{false, {}});
  const cursiv::ValidationCategory* const fastOnly[] = {&cursiv::kFast};
  (void)world.validate(*document, {.categories = fastOnly});
  CHECK(measured->optionsAsked == 0);
  CHECK(world.validator.everyNode == 0);
  int hooks = 0;
  const auto count = [&](const cursiv::Document&, cursiv::ValidationAcceptor&,
                         const cursiv::CancellationToken&) { ++hooks; };
  world.registry->registerBeforeDocument(count);
  world.registry->registerAfterDocument(count);
  CHECK(world.registry->checkCount(fastOnly) == 0);
  CHECK(world.registry->checkCount() == 1);
  (void)world.validate(*document, {.categories = fastOnly});
  CHECK(hooks == 2);
  CHECK(measured->optionsAsked == 0);
  CHECK(world.validator.everyNode == 0);
  (void)world.validate(*document);
  CHECK(measured->optionsAsked == document->parseResult.nodes().size());
  CHECK(world.validator.everyNode == 4);
}

void node_options_are_interruptible() {
  World world;
  auto validator = std::make_unique<SelectiveValidator>(*world.language);
  const auto* measured = validator.get();
  cursiv::CancellationTokenSource cancellation;
  validator->cancelOnOptions = &cancellation;
  world.language->documentValidator = std::move(validator);
  world.registry->registerChecks<&TestValidator::onEveryNode>(world.validator);
  const auto* document = world.build("file:///a.ws", std::string(kSource),
                                     cursiv::BuildOptions{false, {}});
  std::vector<cursiv::Diagnostic> diagnostics;
  CHECK(support::throws<cursiv::OperationCancelled>([&] {
    world.language->documentValidator->validateDocument(
        *document, diagnostics, cancellation.get_token());
  }));
  CHECK(measured->optionsAsked == 1);
  CHECK(world.validator.everyNode == 0);
}

void nested_pruning_preserves_checks_on_siblings() {
  World world;
  auto validator = std::make_unique<SelectiveValidator>(*world.language);
  validator->skipUnderPackage = true;
  validator->skipEntity = true;
  world.language->documentValidator = std::move(validator);
  world.registry->registerChecks<&TestValidator::onEveryNode>(world.validator);
  const auto* document = world.build(
      "file:///a.ws",
      "datatype String package P { package Q { entity A { x : String } } "
      "datatype Hidden } entity B { y : String } package R { datatype T }",
      cursiv::BuildOptions{false, {}});
  (void)world.validate(*document);
  CHECK(world.validator.everyNode == 5);  // root, String, P, y and R
}

// `kBuiltIn` names the runtime's own half; a language filing under it is
// refused loudly, for checks and hooks the same.
void built_in_is_refused_at_registration() {
  World world;
  CHECK(support::throws<cursiv::ValidationRegistrationError>([&] {
    world.registry->registerChecks<&TestValidator::onEntity>(world.validator,
                                                             &cursiv::kBuiltIn);
  }));

  CHECK(support::throws<cursiv::ValidationRegistrationError>([&] {
    world.registry->registerBeforeDocument(
        [](const cursiv::Document&, cursiv::ValidationAcceptor&,
           const cursiv::CancellationToken&) {},
        &cursiv::kBuiltIn);
  }));
}

// The hooks bracket the walk, and a hook has a category like a check: the
// slow one stays silent in a fast pass.
void hooks_run_around_the_walk() {
  World world;
  world.registry->registerBeforeDocument(
      [&world](const cursiv::Document&, cursiv::ValidationAcceptor&,
               const cursiv::CancellationToken&) {
        world.validator.events.emplace_back("before");
      });
  world.registry->registerAfterDocument(
      [&world](const cursiv::Document&, cursiv::ValidationAcceptor&,
               const cursiv::CancellationToken&) {
        world.validator.events.emplace_back("after");
      });
  world.registry->registerBeforeDocument(
      [&world](const cursiv::Document&, cursiv::ValidationAcceptor&,
               const cursiv::CancellationToken&) {
        world.validator.events.emplace_back("slow-before");
      },
      &cursiv::kSlow);
  world.registry->registerChecks<&TestValidator::onEntity>(world.validator);
  const cursiv::Document* const document =
      world.build("file:///a.ws", std::string(kSource));

  world.validator.events.clear();
  const cursiv::ValidationCategory* const fastOnly[] = {&cursiv::kFast};
  (void)world.validate(*document, {.categories = fastOnly});
  const std::vector<std::string> expected = {"before", "entity", "after"};
  CHECK(world.validator.events == expected);
}

// Only the per-node walk is gated on an AST: the document hooks bracket the
// pass even when the parse left none.
void hooks_run_around_the_walk_with_no_ast() {
  World world;
  world.registry->registerBeforeDocument(
      [&world](const cursiv::Document&, cursiv::ValidationAcceptor&,
               const cursiv::CancellationToken&) {
        world.validator.events.emplace_back("before");
      });
  world.registry->registerAfterDocument(
      [&world](const cursiv::Document&, cursiv::ValidationAcceptor&,
               const cursiv::CancellationToken&) {
        world.validator.events.emplace_back("after");
      });
  world.registry->registerChecks<&TestValidator::onEntity>(world.validator);
  cursiv::Document* const document =
      world.build("file:///a.ws", std::string(kSource));
  document->parseResult.value = nullptr;

  world.validator.events.clear();
  (void)world.validate(*document);
  const std::vector<std::string> expected = {"before", "after"};
  CHECK(world.validator.events == expected);
}

// A crashing check costs itself: its failure becomes a diagnostic on the node
// and an observation at the sink, and every other check still runs.
void a_crashing_check_costs_itself_not_the_pass() {
  World world;
  world.registry->registerChecks<&TestValidator::onDataTypeCrash,
                                 &TestValidator::onEntity>(world.validator);
  const cursiv::Document* const document =
      world.build("file:///a.ws", std::string(kSource));
  world.sink->seen.clear();

  const std::vector<cursiv::Diagnostic> diagnostics = world.validate(*document);
  const cursiv::Diagnostic* const crashed =
      find_code(diagnostics, cursiv::kValidationError);
  CHECK(crashed != nullptr);
  CHECK(crashed->message.find("check crashed") != std::string::npos);
  CHECK(find_message(diagnostics, "entity seen") != nullptr);  // pass went on

  bool observed = false;
  for (const cursiv::Observation& o : world.sink->seen)
    if (o.code == cursiv::ObservationCode::ValidationCheckThrew &&
        o.uri == document->uri)
      observed = true;
  CHECK(observed);
}

// The same for a document hook, anchored on the whole document.
void a_crashing_hook_costs_itself_not_the_pass() {
  World world;
  world.registry->registerBeforeDocument([](const cursiv::Document&,
                                            cursiv::ValidationAcceptor&,
                                            const cursiv::CancellationToken&) {
    throw std::runtime_error("hook crashed");
  });
  world.registry->registerChecks<&TestValidator::onEntity>(world.validator);
  const cursiv::Document* const document =
      world.build("file:///a.ws", std::string(kSource));
  world.sink->seen.clear();

  const std::vector<cursiv::Diagnostic> diagnostics = world.validate(*document);
  const cursiv::Diagnostic* const crashed =
      find_code(diagnostics, cursiv::kValidationError);
  CHECK(crashed != nullptr);
  CHECK(crashed->message.find("hook crashed") != std::string::npos);
  CHECK(find_message(diagnostics, "entity seen") != nullptr);

  bool observed = false;
  for (const cursiv::Observation& o : world.sink->seen)
    if (o.code == cursiv::ObservationCode::DocumentCheckThrew &&
        o.uri == document->uri)
      observed = true;
  CHECK(observed);
}

// A crash says what was running, then what it threw: a node check during the
// validation, a document hook during its set-up or its tear-down.
void a_crash_says_what_was_running() {
  World world;
  world.registry->registerBeforeDocument([](const cursiv::Document&,
                                            cursiv::ValidationAcceptor&,
                                            const cursiv::CancellationToken&) {
    throw std::runtime_error("hook before");
  });
  world.registry->registerAfterDocument([](const cursiv::Document&,
                                           cursiv::ValidationAcceptor&,
                                           const cursiv::CancellationToken&) {
    throw std::runtime_error("hook after");
  });
  world.registry->registerChecks<&TestValidator::onDataTypeCrash>(
      world.validator);
  const cursiv::Document* const document = world.build(
      "file:///a.ws", std::string(kSource), cursiv::BuildOptions{false, {}});

  const std::vector<cursiv::Diagnostic> diagnostics = world.validate(*document);
  CHECK(find_message(diagnostics,
                     "An error occurred during set-up of the validation: "
                     "hook before") != nullptr);
  CHECK(find_message(diagnostics,
                     "An error occurred during tear-down of the validation: "
                     "hook after") != nullptr);
  CHECK(find_message(diagnostics,
                     "An error occurred during validation: check crashed") !=
        nullptr);
}

// One method says what a crash becomes, for a node check and a document hook
// the same, and it may let the crash through.
struct Rewording final : cursiv::DefaultValidationRegistry {
  using DefaultValidationRegistry::DefaultValidationRegistry;

  void handleException(std::exception_ptr failure, std::string_view context,
                       cursiv::ValidationAcceptor& accept,
                       const cursiv::AstNode* node) const override {
    if (context.ends_with("tear-down of the validation"))
      std::rethrow_exception(failure);
    accept.diagnostic(
        node != nullptr ? accept.spanOf(*node) : cursiv::TextRange{},
        cursiv::DiagnosticSeverity::Warning,
        node != nullptr ? "a check broke" : "a hook broke");
  }
};

void a_registry_rewords_what_a_crash_becomes() {
  World world;
  world.language->validationRegistry =
      std::make_unique<Rewording>(*world.language);
  world.registry = world.language->validationRegistry.get();
  world.registry->registerBeforeDocument([](const cursiv::Document&,
                                            cursiv::ValidationAcceptor&,
                                            const cursiv::CancellationToken&) {
    throw std::runtime_error("hook before");
  });
  world.registry->registerChecks<&TestValidator::onDataTypeCrash>(
      world.validator);
  const cursiv::Document* const document = world.build(
      "file:///a.ws", std::string(kSource), cursiv::BuildOptions{false, {}});

  const std::vector<cursiv::Diagnostic> diagnostics = world.validate(*document);
  CHECK(find_message(diagnostics, "a check broke") != nullptr);
  CHECK(find_message(diagnostics, "a hook broke") != nullptr);
  CHECK(find_code(diagnostics, cursiv::kValidationError) == nullptr);

  world.registry->registerAfterDocument([](const cursiv::Document&,
                                           cursiv::ValidationAcceptor&,
                                           const cursiv::CancellationToken&) {
    throw std::runtime_error("hook after");
  });
  bool letThrough = false;
  try {
    (void)world.validate(*document);
  } catch (const std::runtime_error& failure) {
    letThrough = std::string_view(failure.what()) == "hook after";
  }
  CHECK(letThrough);
}

// A language rewords the shapes of syntax error it wants, from the default's
// words, and keeps the others' words; a parse it cannot repair too.
struct Tagged final : cursiv::DefaultParserErrorMessageProvider {
  [[nodiscard]] std::string buildDeletedMessage(
      const cursiv::Grammar& grammar, const cursiv::ParseDiagnostic& diagnostic,
      std::string_view text) const override {
    return "skipped: " + DefaultParserErrorMessageProvider::buildDeletedMessage(
                             grammar, diagnostic, text);
  }
  [[nodiscard]] std::string buildInsertedMessage(
      const cursiv::Grammar& grammar, const cursiv::ParseDiagnostic& diagnostic,
      std::string_view text) const override {
    return "missing: " +
           DefaultParserErrorMessageProvider::buildInsertedMessage(
               grammar, diagnostic, text);
  }
  [[nodiscard]] std::string buildNotAllInputParsedMessage(
      std::string_view, cursiv::TextOffset) const override {
    return "left over";
  }
};

void a_provider_rewords_the_shapes_it_overrides() {
  World world;
  world.language->parserErrorMessageProvider = std::make_unique<Tagged>();
  const std::string text =
      "datatype String\nentity { x : String }\n"
      "entity B ] { }\n";
  const cursiv::Document* const document =
      world.build("file:///a.ws", text, cursiv::BuildOptions{false, {}});
  const std::vector<cursiv::Diagnostic> diagnostics = world.validate(*document);

  std::vector<std::string> expected;
  std::size_t skipped = 0, missing = 0;
  const cursiv::DefaultParserErrorMessageProvider plain;
  const cursiv::Grammar& grammar = world.language->parser->getGrammar();
  for (const cursiv::ParseDiagnostic& d : document->parseResult.diagnostics) {
    std::string message = plain.buildMessage(grammar, d, text);
    if (d.kind == cursiv::DiagnosticKind::Deleted) {
      message = "skipped: " + message;
      ++skipped;
    } else if (d.kind == cursiv::DiagnosticKind::Inserted) {
      message = "missing: " + message;
      ++missing;
    }
    expected.push_back(std::move(message));
  }
  std::vector<std::string> published;
  for (const cursiv::Diagnostic& d : diagnostics)
    if (cursiv::dataCode(d) == cursiv::kParseRepaired)
      published.push_back(d.message);
  CHECK(skipped > 0 && missing > 0);
  CHECK(published == expected);

  cursiv::Document* const broken = world.add("file:///b.ws", "!!");
  broken->parseResult = world.language->parser->parse("!!", cursiv::kNoCancel);
  broken->parseResult.accepted = false;
  broken->parseResult.diagnostics.clear();
  CHECK(find_message(world.validate(*broken), "left over") != nullptr);
}

// A language takes over each part of the pass, the walk around the checks and
// the repairs a recovered error offers, whatever the registry holds; a
// `kBuiltIn` pass alone runs none of the walk.
void the_validator_hooks_take_effect() {
  struct Hooked final : cursiv::DefaultDocumentValidator {
    using DefaultDocumentValidator::DefaultDocumentValidator;
    mutable int before = 0;
    mutable int nodes = 0;
    mutable int after = 0;
    mutable int repairs = 0;
    void validateAstBefore(const cursiv::Document&, cursiv::ValidationAcceptor&,
                           const cursiv::ValidationOptions&,
                           const cursiv::CancellationToken&) const override {
      ++before;
    }
    void validateAstNodes(const cursiv::Document&, cursiv::ValidationAcceptor&,
                          const cursiv::ValidationOptions&,
                          const cursiv::CancellationToken&) const override {
      ++nodes;
    }
    void validateAstAfter(const cursiv::Document&,
                          cursiv::ValidationAcceptor& accept,
                          const cursiv::ValidationOptions&,
                          const cursiv::CancellationToken&) const override {
      ++after;
      accept.information(cursiv::TextRange{0, 1}, "after seen");
    }
    void attachRepairActions(const cursiv::Document&, cursiv::TextRange,
                             const cursiv::ParseDiagnostic&,
                             cursiv::Diagnostic&) const override {
      ++repairs;
    }
  };
  World world;
  auto validator = std::make_unique<Hooked>(*world.language);
  const Hooked& hooked = *validator;
  world.language->documentValidator = std::move(validator);
  const cursiv::Document* const document =
      world.build("file:///a.ws", "datatype String\nentity A { x  String }\n",
                  cursiv::BuildOptions{false, {}});
  CHECK(find_message(world.validate(*document), "after seen") != nullptr);
  world.registry->registerChecks<&TestValidator::onEntity>(world.validator);
  const cursiv::ValidationCategory* const slowOnly[] = {&cursiv::kSlow};
  CHECK(find_message(world.validate(*document, {.categories = slowOnly}),
                     "after seen") != nullptr);
  const cursiv::ValidationCategory* const builtInOnly[] = {&cursiv::kBuiltIn};
  CHECK(find_message(world.validate(*document, {.categories = builtInOnly}),
                     "after seen") == nullptr);
  const std::vector<cursiv::Diagnostic> diagnostics = world.validate(*document);
  CHECK(hooked.before == 3 && hooked.nodes == 3 && hooked.after == 3);
  CHECK(hooked.repairs >= 1);
  CHECK(find_message(diagnostics, "entity seen") == nullptr);
}

// The two stops: after a repaired parse, after a broken link -- each keeps
// the built-in half's verdicts and skips the checks.
void the_two_stops_skip_the_checks() {
  World world;
  world.registry->registerChecks<&TestValidator::onEntity>(world.validator);

  const cursiv::Document* const repaired =
      world.build("file:///a.ws", "datatype String\nentity A { x  String }\n");
  std::vector<cursiv::Diagnostic> diagnostics =
      world.validate(*repaired, {.stopAfterParsingErrors = true});
  CHECK(find_code(diagnostics, cursiv::kParseRepaired) != nullptr);
  CHECK(find_message(diagnostics, "entity seen") == nullptr);

  const cursiv::Document* const broken = world.build(
      "file:///b.ws", "datatype String\nentity A { x : Missing }\n");
  diagnostics = world.validate(*broken, {.stopAfterLinkingErrors = true});
  CHECK(find_code(diagnostics, cursiv::kLinkingError) != nullptr);
  CHECK(find_message(diagnostics, "entity seen") == nullptr);

  const cursiv::ValidationCategory* const fastOnly[] = {&cursiv::kFast};
  for (const auto* document : {repaired, broken}) {
    diagnostics = world.validate(*document, {.categories = fastOnly,
                                             .stopAfterParsingErrors = true,
                                             .stopAfterLinkingErrors = true});
    CHECK(find_message(diagnostics, "entity seen") != nullptr);
    CHECK(find_code(diagnostics, cursiv::kLinkingError) == nullptr);
    CHECK(find_code(diagnostics, cursiv::kParseRepaired) == nullptr);
  }

  // The witness: without the stop, the same document reaches the checks.
  diagnostics = world.validate(*broken);
  CHECK(find_message(diagnostics, "entity seen") != nullptr);
}

// A code action reads the failed name, concrete container type and property
// from the diagnostic data.
void a_linking_error_names_its_member() {
  World world;
  const cursiv::Document* const document = world.build(
      "file:///a.ws", "datatype String\nentity A { x : Missing }\n");
  const std::vector<cursiv::Diagnostic> diagnostics = world.validate(*document);
  const cursiv::Diagnostic* const error =
      find_code(diagnostics, cursiv::kLinkingError);
  CHECK(error != nullptr);
  CHECK(error->message.find("Missing") != std::string::npos);
  const auto* text = error->dataField(cursiv::kLinkingRefText);
  CHECK(text && text->string() == "Missing");
  const auto* owner = error->dataField(cursiv::kLinkingContainerType);
  CHECK(owner && owner->string() == "Feature");
  const auto* property = error->dataField(cursiv::kLinkingProperty);
  CHECK(property && property->string() == "type");
}

// One diagnostic's fix rows, asked as a request of one.
cursiv::JsonValue::Array fixes_of(const cursiv::Document& document,
                                  const cursiv::Diagnostic& error) {
  const cursiv::Diagnostic* const one[] = {&error};
  unsigned spelt = 0;
  return cursiv::detail::spelling_actions(document, one, spelt,
                                          cursiv::kNoCancel)
      .front();
}

// The names a row set would write, nearest first.
std::vector<std::string> names_in(const cursiv::JsonValue::Array& rows) {
  std::vector<std::string> names;
  for (const cursiv::JsonValue& row : rows) {
    if (const auto* text = row.field(cursiv::detail::kNewTextField))
      names.push_back(text->string());
  }
  return names;
}

// What a broken reference's fix would replace it with, nearest first.
std::vector<std::string> spellings_of(const cursiv::Document& document,
                                      const cursiv::Diagnostic* error) {
  if (error == nullptr) return {};
  return names_in(fixes_of(document, *error));
}

// A misspelled reference is offered the near names in scope, nearest first;
// a case difference outranks an edit. Nothing is near a name unlike all
// others, or a name too short to compare.
void a_misspelt_reference_offers_its_neighbours() {
  World world;
  const cursiv::Document* const near =
      world.build("file:///a.ws",
                  "datatype String\ndatatype Stringy\ndatatype Far\n"
                  "entity A { x : Strng }\n");
  std::vector<cursiv::Diagnostic> diagnostics = world.validate(*near);
  const cursiv::Diagnostic* error =
      find_code(diagnostics, cursiv::kLinkingError);
  CHECK(error != nullptr);
  CHECK((spellings_of(*near, error) ==
         std::vector<std::string>{"String", "Stringy"}));
  if (error != nullptr) {
    const cursiv::JsonValue::Array rows = fixes_of(*near, *error);
    CHECK(!rows.empty());
    if (rows.empty()) return;
    const cursiv::JsonValue& row = rows[0];
    const auto field = [&](std::string_view name) {
      return row.object().find(std::string(name))->second;
    };
    CHECK(field(cursiv::detail::kTitleField).string() ==
          "Replace with 'String'");
    CHECK(field(cursiv::detail::kBeginField).integer() ==
          static_cast<std::int64_t>(error->range.begin));
    CHECK(field(cursiv::detail::kEndField).integer() ==
          static_cast<std::int64_t>(error->range.end));
    CHECK(field(cursiv::detail::kRevisionField).integer() ==
          static_cast<std::int64_t>(near->buildRevision));
  }

  const cursiv::Document* const cased =
      world.build("file:///b.ws",
                  "datatype String\ndatatype Strin\nentity B { x : string }\n");
  diagnostics = world.validate(*cased);
  // `Stringy` stands in the other document: at one distance, this one first.
  CHECK((spellings_of(*cased, find_code(diagnostics, cursiv::kLinkingError)) ==
         std::vector<std::string>{"String", "Strin", "Stringy"}));

  const cursiv::Document* const unlike = world.build(
      "file:///c.ws", "datatype String\nentity C { x : Zzzzzzzz }\n");
  diagnostics = world.validate(*unlike);
  error = find_code(diagnostics, cursiv::kLinkingError);
  CHECK(error != nullptr && spellings_of(*unlike, error).empty());

  const cursiv::Document* const tiny =
      world.build("file:///d.ws", "datatype Ab\nentity D { x : Ac }\n");
  diagnostics = world.validate(*tiny);
  error = find_code(diagnostics, cursiv::kLinkingError);
  CHECK(error != nullptr && spellings_of(*tiny, error).empty());
}

// The lookup is the quick fix's, never the validation's: a pass over a
// misspelt reference walks no scope for neighbours and writes no row; the
// fix, asked for, walks it once.
void the_validation_looks_up_no_neighbour() {
  struct Counting final : cursiv::DefaultScopeProvider {
    using DefaultScopeProvider::DefaultScopeProvider;
    using DefaultScopeProvider::visitScopeEntries;
    mutable int walks = 0;
    bool visitScopeEntries(
        const cursiv::ReferenceInfo& context,
        cursiv::FunctionRef<bool(const cursiv::AstNodeDescription&)> visitor)
        const override {
      ++walks;
      return DefaultScopeProvider::visitScopeEntries(context, visitor);
    }
  };
  World world;
  auto counting = std::make_unique<Counting>(*world.language);
  const Counting* const scope = counting.get();
  world.language->scopeProvider = std::move(counting);
  const cursiv::Document* const document =
      world.build("file:///a.ws", "datatype String\nentity A { x : Strng }\n");
  scope->walks = 0;
  const std::vector<cursiv::Diagnostic> diagnostics = world.validate(*document);
  const cursiv::Diagnostic* const error =
      find_code(diagnostics, cursiv::kLinkingError);
  CHECK(error != nullptr);
  if (error == nullptr) return;
  CHECK(scope->walks == 0);
  CHECK(!error->dataField(cursiv::detail::kDefaultCodeActionsKey));
  CHECK(fixes_of(*document, *error).size() == 1);
  CHECK(scope->walks == 1);
}

// The lookup stops after the first sites: a document every reference of
// which is broken is not misspelt.
void a_document_broken_everywhere_stops_being_spelt() {
  World world;
  std::string text = "datatype String\nentity E {";
  for (int i = 0; i < 70; ++i) text += " f" + std::to_string(i) + " : Strng";
  text += " }\n";
  const cursiv::Document* const document =
      world.build("file:///e.ws", std::move(text));
  const std::vector<cursiv::Diagnostic> diagnostics = world.validate(*document);
  std::vector<const cursiv::Diagnostic*> broken;
  for (const cursiv::Diagnostic& d : diagnostics)
    if (d.dataField(cursiv::kLinkingRefText)) broken.push_back(&d);
  unsigned spelt = 0;
  unsigned named = 0;
  for (const cursiv::JsonValue::Array& rows : cursiv::detail::spelling_actions(
           *document, broken, spelt, cursiv::kNoCancel))
    if (!names_in(rows).empty()) ++named;
  CHECK(broken.size() == 70);
  CHECK(named == 64);
  // The bound holds over every call of one request: a later call of the same
  // request spells nothing, a request of its own spells the last site too.
  const cursiv::Diagnostic* const last[] = {broken.back()};
  CHECK(cursiv::detail::spelling_actions(*document, last, spelt,
                                         cursiv::kNoCancel)
            .front()
            .empty());
  CHECK(names_in(fixes_of(*document, *broken.back())).size() == 1);
}

// The lookup walks each site's whole scope: a stopped request ends it.
void a_stopped_request_stops_the_spelling() {
  World world;
  const cursiv::Document* const document =
      world.build("file:///e.ws", "datatype String\nentity E { f : Strng }\n");
  const std::vector<cursiv::Diagnostic> diagnostics = world.validate(*document);
  std::vector<const cursiv::Diagnostic*> all;
  for (const cursiv::Diagnostic& d : diagnostics) all.push_back(&d);
  cursiv::CancellationTokenSource stop;
  stop.request_stop();
  unsigned spelt = 0;
  CHECK(support::throws<cursiv::OperationCancelled>([&] {
    (void)cursiv::detail::spelling_actions(*document, all, spelt,
                                           stop.get_token());
  }));
}

// A stop asked while the scope is walked for a spelling ends the walk at the
// next name, not at the end of the scope.
void a_stop_during_the_scope_walk_ends_it() {
  cursiv::CancellationTokenSource stop;
  bool armed = false;
  // Asks the stop at the first name it hands over, once armed.
  struct Stopping final : cursiv::ScopeProvider {
    std::unique_ptr<const cursiv::ScopeProvider> inner;
    cursiv::CancellationTokenSource* stop = nullptr;
    const bool* armed = nullptr;
    const cursiv::AstNodeDescription* getScopeEntry(
        const cursiv::ReferenceInfo& context,
        std::string_view name) const override {
      return inner->getScopeEntry(context, name);
    }
    bool visitScopeEntries(
        const cursiv::ReferenceInfo& context,
        cursiv::FunctionRef<bool(const cursiv::AstNodeDescription&)> visitor)
        const override {
      return inner->visitScopeEntries(
          context, [&](const cursiv::AstNodeDescription& entry) {
            if (*armed) stop->request_stop();
            return visitor(entry);
          });
    }
    bool visitScopeEntries(
        const cursiv::ReferenceInfo& context, std::string_view name,
        cursiv::FunctionRef<bool(const cursiv::AstNodeDescription&)> visitor)
        const override {
      return inner->visitScopeEntries(context, name, visitor);
    }
  };
  cursiv::SharedCoreServices shared;
  cursiv::installDefaultSharedCoreServices(shared);
  cursiv::CoreServices& language = support::add_workspace<cursiv::CoreServices>(
      shared, [&](cursiv::CoreServices& services) {
        auto stopping = std::make_unique<Stopping>();
        stopping->inner = std::move(services.scopeProvider);
        stopping->stop = &stop;
        stopping->armed = &armed;
        services.scopeProvider = std::move(stopping);
      });
  cursiv::Document* const document = support::add(
      shared, "file:///s.ws", "datatype String\nentity E { f : Strng }\n");
  cursiv::Document* const set[] = {document};
  shared.documentBuilder->build(set, cursiv::kNoCancel);
  std::vector<cursiv::Diagnostic> diagnostics;
  language.documentValidator->validateDocument(*document, diagnostics,
                                               cursiv::kNoCancel);
  std::vector<const cursiv::Diagnostic*> all;
  for (const cursiv::Diagnostic& d : diagnostics) all.push_back(&d);
  armed = true;
  unsigned spelt = 0;
  CHECK(support::throws<cursiv::OperationCancelled>([&] {
    (void)cursiv::detail::spelling_actions(*document, all, spelt,
                                           stop.get_token());
  }));
}

// A work-bound note is no repair: with a clean tree the checks still run under
// the stop, and with a refusal the syntax error is still reported.
void a_bound_alone_is_no_parse_fault() {
  World world;
  world.registry->registerChecks<&TestValidator::onEntity>(world.validator);
  const std::string text = "datatype String\nentity A extends String { }\n";
  cursiv::Document* const document = world.build("file:///a.ws", text);
  CHECK(document->parseResult.diagnostics.empty());
  cursiv::ParseDiagnostic bound;
  bound.kind = cursiv::DiagnosticKind::Bounded;
  document->parseResult.diagnostics.push_back(bound);
  CHECK(
      find_message(world.validate(*document, {.stopAfterParsingErrors = true}),
                   "entity seen") != nullptr);
  document->parseResult.accepted = false;
  CHECK(find_code(world.validate(*document), cursiv::kSyntaxError) != nullptr);
}

// A refusal that says nothing must not read as a clean document: this
// grammar's recovery always leaves a record, so the silent refusal the guard
// exists for is staged by erasing what it said.
void an_unrepaired_parse_is_one_syntax_error() {
  World world;
  cursiv::Document* const document = world.add("file:///a.ws", "!!");
  document->parseResult =
      world.language->parser->parse("!!", cursiv::kNoCancel);
  // The recovery reads everything, so the silent refusal is staged: the
  // guard exists for a result no engine returns.
  CHECK(document->parseResult.accepted);
  document->parseResult.accepted = false;
  document->parseResult.diagnostics.clear();
  const std::vector<cursiv::Diagnostic> diagnostics = world.validate(*document);
  CHECK(find_code(diagnostics, cursiv::kSyntaxError) != nullptr);
}

// The other branch of the same guard: no entry root at all names the whole
// document, never a tail past it.
void a_never_entered_parse_names_the_whole_document() {
  World world;
  cursiv::Document* const document = world.add("file:///a.ws", "");
  document->parseResult = cursiv::ParseResult{};
  const std::vector<cursiv::Diagnostic> diagnostics = world.validate(*document);
  const cursiv::Diagnostic* const error =
      find_code(diagnostics, cursiv::kSyntaxError);
  CHECK(error != nullptr);
  CHECK(error->message == "Syntax error: the document could not be parsed.");

  int before = 0, after = 0;
  world.registry->registerBeforeDocument(
      [&](const cursiv::Document&, cursiv::ValidationAcceptor&,
          const cursiv::CancellationToken&) { ++before; });
  world.registry->registerAfterDocument(
      [&](const cursiv::Document&, cursiv::ValidationAcceptor&,
          const cursiv::CancellationToken&) { ++after; });
  CHECK(find_code(world.validate(*document, {.stopAfterParsingErrors = true}),
                  cursiv::kSyntaxError) != nullptr);
  CHECK(before == 0 && after == 0);
  (void)world.validate(*document);
  CHECK(before == 1 && after == 1);
}

// The anchors are placed where the grammar wrote: `.property` on the record
// that wrote the member, `.keyword` on the spelling.
void anchors_are_placed_where_the_grammar_wrote() {
  World world;
  world.registry->registerChecks<&TestValidator::onEntity>(world.validator);
  world.registry->registerChecks<&TestValidator::onEntityKeyword>(
      world.validator);
  const cursiv::Document* const document =
      world.build("file:///a.ws", std::string(kSource));
  const std::vector<cursiv::Diagnostic> diagnostics = world.validate(*document);

  const cursiv::Diagnostic* const onName =
      find_message(diagnostics, "entity seen");
  CHECK(onName != nullptr);
  const cursiv::TextOffset name =
      static_cast<cursiv::TextOffset>(kSource.find("A {"));
  CHECK(onName->range.begin == name && onName->range.end == name + 1);

  const cursiv::Diagnostic* const onKeyword =
      find_message(diagnostics, "keyword seen");
  CHECK(onKeyword != nullptr);
  const cursiv::TextOffset keyword =
      static_cast<cursiv::TextOffset>(kSource.find("entity"));
  CHECK(onKeyword->range.begin == keyword &&
        onKeyword->range.end == keyword + 6);

  // The language reads `entity` in either case: the anchor covers the word
  // in any case it was written.
  const cursiv::Document* const cased =
      world.build("file:///b.ws", "datatype Text\nEnTiTy B {}\n");
  const std::vector<cursiv::Diagnostic> casedDiagnostics =
      world.validate(*cased);
  const cursiv::Diagnostic* const onCased =
      find_message(casedDiagnostics, "keyword seen");
  CHECK(onCased != nullptr);
  if (onCased != nullptr)
    CHECK(onCased->range.begin == 14 && onCased->range.end == 20);
}

// A deletion resumes on a token already in the text: writing it again is no
// fix, so the repair carries no edit row.
void a_deletion_offers_no_quick_fix() {
  World world;
  const cursiv::Document* const document =
      world.build("file:///a.ws", "datatype String\n) datatype Other\n");
  const cursiv::Diagnostic* const repaired =
      find_code(document->diagnostics, cursiv::kParseRepaired);
  CHECK(repaired != nullptr);
  if (repaired == nullptr) return;
  CHECK(repaired->message == "Unexpected ')', expecting 'datatype'.");
  CHECK(!repaired->code.has_value());
  CHECK(!repaired->dataField(cursiv::detail::kDefaultCodeActionsKey));
}

// A construct given up keeps the text it read: its fix writes the token it
// still needed after that text, and its message says so, never as a typo.
void a_given_up_construct_keeps_its_text() {
  World world;
  const cursiv::ParseResult colonless = world.language->parser->parse(
      "datatype String\nentity A { x  String }\n", cursiv::kNoCancel);
  CHECK(!colonless.diagnostics.empty());
  if (colonless.diagnostics.empty()) return;
  const std::string text(kSource);
  struct Case {
    cursiv::TextOffset begin;
    cursiv::TextOffset end;
    std::string_view message;
  };
  const auto x = static_cast<cursiv::TextOffset>(text.find("x :"));
  for (const auto& [begin, end, message] :
       {Case{x, x + 1, "Expecting ':' after 'x'."},
        Case{x, static_cast<cursiv::TextOffset>(text.size()),
             "Expecting ':' but found end of input."}}) {
    cursiv::Document* const document =
        world.build("file:///a" + std::to_string(end) + ".ws", text);
    cursiv::ParseDiagnostic given;
    given.kind = cursiv::DiagnosticKind::Incomplete;
    given.element = colonless.diagnostics.front().element;
    given.begin = begin;
    given.end = end;
    document->parseResult.diagnostics.push_back(given);
    const std::vector<cursiv::Diagnostic> diagnostics =
        world.validate(*document);
    const cursiv::Diagnostic* const repaired =
        find_code(diagnostics, cursiv::kParseRepaired);
    CHECK(repaired != nullptr);
    if (repaired == nullptr) return;
    CHECK(repaired->message == message);
    const auto* rows =
        repaired->dataField(cursiv::detail::kDefaultCodeActionsKey);
    CHECK(rows && rows->isArray() && rows->array().size() == 1);
    if (!rows || !rows->isArray()) return;
    for (const cursiv::JsonValue& row : rows->array()) {
      CHECK(row.field(cursiv::detail::kTitleField)->string() == "Insert ':'");
      CHECK(row.field(cursiv::detail::kBeginField)->integer() == end);
      CHECK(row.field(cursiv::detail::kEndField)->integer() == end);
    }
  }
}

// The build publishes a repair with its edit rows, and applying the edit
// really fixes the document. The LSP provider's projection is in presentation.
void a_repairs_quick_fix_really_fixes() {
  World world;
  const std::string text = "datatype String\nentity A { x  String }\n";
  const cursiv::Document* const document = world.build("file:///a.ws", text);
  const cursiv::Diagnostic* const repaired =
      find_code(document->diagnostics, cursiv::kParseRepaired);
  CHECK(repaired != nullptr);
  if (!repaired) return;
  const auto* rows =
      repaired->dataField(cursiv::detail::kDefaultCodeActionsKey);
  CHECK(rows && rows->isArray() && !rows->array().empty());
  if (!rows || !rows->isArray() || rows->array().empty()) return;

  const auto& row = rows->array().front();
  const auto begin = row.field(cursiv::detail::kBeginField)->integer();
  const auto end = row.field(cursiv::detail::kEndField)->integer();
  const auto& newText = *row.field(cursiv::detail::kNewTextField);
  std::string fixed = text;
  fixed.replace(static_cast<std::size_t>(begin),
                static_cast<std::size_t>(end - begin), newText.string());
  const cursiv::ParseResult reparsed =
      world.language->parser->parse(fixed, cursiv::kNoCancel);
  CHECK(static_cast<bool>(reparsed) && reparsed.diagnostics.empty());
}

// Equal offsets keep their emission order when two sorted runs merge.
void the_answer_comes_back_in_document_order() {
  World world;
  world.registry->registerChecks<&TestValidator::onEntityUnordered>(
      world.validator);
  const cursiv::Document* const document =
      world.build("file:///a.ws", "datatype String\nentity A { x : String }\n");
  const std::vector<cursiv::Diagnostic> diagnostics = world.validate(*document);

  std::vector<std::string> order;
  for (const cursiv::Diagnostic& diagnostic : diagnostics)
    order.push_back(diagnostic.message);
  const std::vector<std::string> expected{"first", "second", "third", "last"};
  CHECK(order == expected);
}

// A large walk crosses task-run boundaries. Equal-position diagnostics keep
// their per-node emission order whether there are workers or not, while node
// anchors must remain independent of the acceptor's cached last node.
void large_walk_keeps_its_diagnostics_without_workers() {
  struct Check {
    void onRoot(const ws::ast::Workspace&,
                cursiv::ValidationAcceptor& accept) const {
      accept.warning(cursiv::TextRange{10, 11}, "root").code("order");
    }
    void onEntity(const ws::ast::Entity& node,
                  cursiv::ValidationAcceptor& accept) const {
      accept
          .warning(cursiv::TextRange{10, 11}, "first " + std::string(node.name))
          .code("order");
      accept
          .warning(cursiv::TextRange{10, 11},
                   "second " + std::string(node.name))
          .code("order");
      accept.hint(node, "name " + std::string(node.name))
          .property<&ws::ast::AbstractElement::name>();
    }
  } check;
  std::string text = "datatype String\n";
  for (std::size_t i = 0; i < 1024; ++i)
    text += "entity E" + std::to_string(i) + " { x : String }\n";
  std::vector<cursiv::Diagnostic> serial;
  for (const auto workers : kWorkerCounts) {
    World world;
    world.shared.taskScheduler =
        std::make_unique<cursiv::TaskScheduler>(workers);
    world.registry->registerChecks<&Check::onRoot>(check);
    world.registry->registerChecks<&Check::onEntity>(check);
    world.registry->registerBeforeDocument(
        [](const auto&, cursiv::ValidationAcceptor& accept, const auto&) {
          for (unsigned i = 0; i < 513; ++i)
            accept.hint(cursiv::TextRange{10, 11}, "before");
        });
    world.registry->registerAfterDocument(
        [](const auto&, cursiv::ValidationAcceptor& accept, const auto&) {
          accept.hint(cursiv::TextRange{10, 11}, "after");
        });
    const cursiv::Document* const document =
        world.build("file:///large.ws", text, cursiv::BuildOptions{false, {}});
    CHECK(document->parseResult.nodes().size() > 1024);
    std::vector<cursiv::Diagnostic> diagnostics = world.validate(*document);
    constexpr std::size_t nodeDiagnostics = 1 + 3 * 1024;
    constexpr std::size_t total = 513 + nodeDiagnostics + 1;
    CHECK(diagnostics.size() == total);
    if (diagnostics.size() != total) return;
    CHECK(diagnostics[512].message == "before");
    CHECK(diagnostics[513].message == "root");
    CHECK(diagnostics[513 + 1 + 2 * 1024].message == "after");

    if (workers <= 1) {
      struct Walk : cursiv::DefaultDocumentValidator {
        using DefaultDocumentValidator::DefaultDocumentValidator;
        using DefaultDocumentValidator::validateAstNodes;
      } walk(*world.language);
      std::size_t emitted = 0;
      const auto collect = [&](cursiv::Diagnostic&& diagnostic) {
        CHECK(diagnostic.source == "custom");
        ++emitted;
      };
      cursiv::ValidationAcceptor accept(collect, *document, "custom");
      walk.validateAstNodes(*document, accept, {}, cursiv::kNoCancel);
      CHECK(emitted == nodeDiagnostics);
    }
    if (workers == 0) {
      serial = std::move(diagnostics);
      continue;
    }
    CHECK(diagnostics.size() == serial.size());
    if (diagnostics.size() != serial.size()) return;
    for (std::size_t i = 0; i < serial.size(); ++i) {
      CHECK(diagnostics[i].message == serial[i].message);
      CHECK(diagnostics[i].range.begin == serial[i].range.begin);
      CHECK(diagnostics[i].range.end == serial[i].range.end);
      CHECK(diagnostics[i].severity == serial[i].severity);
      CHECK(diagnostics[i].source ==
            world.language->languageMetaData.languageId);
      CHECK(diagnostics[i].code == serial[i].code);
    }
  }
}

// A diagnostic on a deep node of the validated document finds its span and
// its anchor without walking up to the root: a deep chain reports in linear
// time.
void a_deep_chain_reports_every_node_in_linear_time() {
  struct Check {
    void onPackage(const ws::ast::PackageDeclaration& node,
                   cursiv::ValidationAcceptor& accept) const {
      accept.error(node, "package").keyword("package");
    }
  } check;
  // Unoptimised code runs the same work many times slower.
#ifdef NDEBUG
  constexpr auto kLimit = std::chrono::seconds(1);
#else
  constexpr auto kLimit = std::chrono::seconds(15);
#endif
  constexpr std::size_t kDepth = 40000;
  std::string text;
  for (std::size_t i = 0; i < kDepth; ++i) text += "package a {";
  text.append(kDepth, '}');
  World world;
  world.shared.taskScheduler = std::make_unique<cursiv::TaskScheduler>(0);
  world.registry->registerChecks<&Check::onPackage>(check);
  const cursiv::Document* const document =
      world.add("file:///deep.ws", std::move(text));
  const auto begin = std::chrono::steady_clock::now();
  const std::vector<cursiv::Diagnostic> diagnostics = world.validate(*document);
  CHECK(std::chrono::steady_clock::now() - begin < kLimit);
  CHECK(diagnostics.size() == kDepth);
  if (diagnostics.size() == kDepth)
    CHECK(diagnostics.back().range.begin == 11 * (kDepth - 1) &&
          diagnostics.back().range.end == 11 * (kDepth - 1) + 7);
}

// A refusal holds on a walk spread over workers as on a single one.
void a_large_walk_honours_the_node_options() {
  struct Check {
    void onNode(const cursiv::AstNode& node,
                cursiv::ValidationAcceptor& accept) const {
      accept.hint(node, "seen");
    }
  } check;
  std::string text = "datatype String\n";
  for (std::size_t i = 0; i < 1024; ++i)
    text += "entity E" + std::to_string(i) + " { x : String }\n";
  for (const auto workers : kWorkerCounts) {
    World world;
    world.shared.taskScheduler =
        std::make_unique<cursiv::TaskScheduler>(workers);
    auto validator = std::make_unique<SelectiveValidator>(*world.language);
    validator->skipEntity = true;
    validator->skipUnderEntity = true;
    world.language->documentValidator = std::move(validator);
    world.registry->registerChecks<&Check::onNode>(check);
    const cursiv::Document* const document =
        world.build("file:///large.ws", text, cursiv::BuildOptions{false, {}});
    CHECK(world.validate(*document).size() == 2);  // the root and the type
  }
}

}  // namespace

void run() {
  the_validator_hooks_take_effect();
  absent_categories_skip_the_node_walk();
  a_large_walk_honours_the_node_options();
  node_options_are_interruptible();
  nested_pruning_preserves_checks_on_siblings();
  dispatch_follows_the_family_and_exact_stays_exact();
  a_custom_registry_receives_each_method_in_order();
  an_unknown_check_target_is_refused();
  a_wide_family_files_in_linear_time();
  the_node_hook_takes_a_node_or_its_subtree_out();
  a_category_names_who_runs();
  built_in_is_refused_at_registration();
  hooks_run_around_the_walk();
  hooks_run_around_the_walk_with_no_ast();
  a_crashing_check_costs_itself_not_the_pass();
  a_crashing_hook_costs_itself_not_the_pass();
  a_crash_says_what_was_running();
  a_registry_rewords_what_a_crash_becomes();
  a_provider_rewords_the_shapes_it_overrides();
  the_two_stops_skip_the_checks();
  a_linking_error_names_its_member();
  a_misspelt_reference_offers_its_neighbours();
  the_validation_looks_up_no_neighbour();
  a_document_broken_everywhere_stops_being_spelt();
  a_stopped_request_stops_the_spelling();
  a_stop_during_the_scope_walk_ends_it();
  an_unrepaired_parse_is_one_syntax_error();
  a_bound_alone_is_no_parse_fault();
  a_never_entered_parse_names_the_whole_document();
  anchors_are_placed_where_the_grammar_wrote();
  a_repairs_quick_fix_really_fixes();
  a_deletion_offers_no_quick_fix();
  a_given_up_construct_keeps_its_text();
  a_deep_chain_reports_every_node_in_linear_time();
  the_answer_comes_back_in_document_order();
  large_walk_keeps_its_diagnostics_without_workers();
}

}  // namespace document_validator

// The workspace language's own cycle check, which walks `extends` across
// documents: after an edit, every document the update rebuilds says what a
// fresh build would say, even when the walk goes through one it left alone.
namespace cross_document {

namespace {

constexpr std::string_view kCycle =
    "Entity extends itself, directly or through a cycle.";

// A workspace on a disk the test writes: each write is reported as an editor
// saving those files would report it.
struct Disk {
  cursiv::MemoryFileSystemProvider* files = nullptr;
  cursiv::CoreLanguage<ws::WorkspaceCoreServices,
                       ws::WorkspaceSharedCoreServices>
      services = make(files);

  static cursiv::CoreLanguage<ws::WorkspaceCoreServices,
                              ws::WorkspaceSharedCoreServices>
  make(cursiv::MemoryFileSystemProvider*& files) {
    auto disk = std::make_unique<cursiv::MemoryFileSystemProvider>();
    files = disk.get();
    return cursiv::createLanguage<ws::WorkspaceCoreServices,
                                  ws::WorkspaceSharedCoreServices,
                                  ws::install_core_module>(std::move(disk));
  }

  void write(const std::vector<std::pair<std::string, std::string>>& written) {
    std::vector<std::string_view> uris;
    for (const auto& [uri, text] : written) {
      files->addFile(uri, text);
      uris.emplace_back(uri);
    }
    services.shared->documentBuilder->update(uris, {}, cursiv::kNoCancel);
  }

  [[nodiscard]] std::size_t cycles(std::string_view uri) const {
    const auto document = services.shared->documents->getDocument(uri);
    CHECK(document != nullptr);
    if (document == nullptr) return 0;
    std::size_t said = 0;
    for (const cursiv::Diagnostic& diagnostic : document->diagnostics)
      if (diagnostic.message == kCycle) ++said;
    return said;
  }
};

constexpr std::string_view kA = "file:///a.ws";
constexpr std::string_view kB = "file:///b.ws";
constexpr std::string_view kC = "file:///c.ws";

void a_cycle_closed_in_another_document_is_an_error_in_both() {
  Disk disk;
  disk.write({{std::string(kA), "entity A extends B {\n}\n"},
              {std::string(kB), "entity B {\n}\n"}});
  CHECK(disk.cycles(kA) == 0);
  CHECK(disk.cycles(kB) == 0);
  disk.write({{std::string(kB), "entity B extends A {\n}\n"}});
  CHECK(disk.cycles(kA) == 1);
  CHECK(disk.cycles(kB) == 1);
}

// `a` names nothing that changed, but the walks from `b` and `c` go through
// it; `E` is on no loop, but its walk never ends. `a`'s verdict changes when
// the edit relinks `b`, and again when the loop is opened.
void a_cycle_through_an_untouched_document_is_an_error() {
  Disk disk;
  disk.write({{std::string(kA), "entity A extends B {\n}\n"},
              {std::string(kB), "entity B extends C {\n}\n"},
              {std::string(kC), "entity C {\n}\n"}});
  CHECK(disk.cycles(kA) == 0);
  CHECK(disk.cycles(kB) == 0);
  CHECK(disk.cycles(kC) == 0);
  disk.write({{std::string(kC),
               "entity C extends A {\n}\n"
               "entity E extends C {\n}\n"}});
  CHECK(disk.cycles(kA) == 1);
  CHECK(disk.cycles(kB) == 1);
  CHECK(disk.cycles(kC) == 2);
  disk.write({{std::string(kC), "entity C {\n}\n"}});
  CHECK(disk.cycles(kA) == 0);
  CHECK(disk.cycles(kB) == 0);
  CHECK(disk.cycles(kC) == 0);
}

// A loop closed two documents away: `a` names only `b`, and the edit is in
// `c`, which `b` names.
void a_cycle_closed_two_documents_away_is_an_error_at_the_start() {
  Disk disk;
  disk.write({{std::string(kA), "entity A extends B {\n}\n"},
              {std::string(kB), "entity B extends C {\n}\n"},
              {std::string(kC), "entity C {\n}\n"}});
  CHECK(disk.cycles(kA) == 0);
  disk.write({{std::string(kC), "entity C extends C {\n}\n"}});
  CHECK(disk.cycles(kA) == 1);
  CHECK(disk.cycles(kB) == 1);
  CHECK(disk.cycles(kC) == 1);
}

// A name is visible at every level of nesting: through 1500 packages from the
// root, and from halfway with the packages below only. A name one level short
// resolves nowhere.
void deep_packages_name_their_types_at_every_level() {
  Disk disk;
  constexpr int kDepth = 1500;
  std::string whole;
  std::string half;
  for (int i = 0; i < kDepth; ++i) {
    whole += "p" + std::to_string(i) + ".";
    if (i > kDepth / 2) half += "p" + std::to_string(i) + ".";
  }
  std::string text =
      "entity Root { r : " + whole + "E\n s : " + whole.substr(3) + "E }\n";
  for (int i = 0; i < kDepth; ++i) {
    text += "package p" + std::to_string(i) + " {\n";
    if (i == kDepth / 2) text += "entity Half { h : " + half + "E }\n";
  }
  text += "entity E {\n}\n" + std::string(kDepth, '}') + "\n";
  disk.write({{std::string(kA), text}});
  const auto document = disk.services.shared->documents->getDocument(kA);
  CHECK(document != nullptr);
  if (document == nullptr) return;
  const auto* const root = document->parseResult.valueAs<ws::ast::Workspace>();
  const auto* const entity =
      root == nullptr ? nullptr
                      : cursiv::ast_cast<ws::ast::Entity>(root->elements[0]);
  CHECK(entity != nullptr && entity->features.size() == 2);
  if (entity == nullptr || entity->features.size() != 2) return;
  const cursiv::AstNode* const e = entity->features[0]->type.get();
  CHECK(e != nullptr);
  CHECK(entity->features[1]->type.get() == nullptr);
  const ws::ast::Entity* halfway = nullptr;
  for (const cursiv::AstNode* node : document->parseResult.nodes())
    if (const auto* at = cursiv::ast_cast<ws::ast::Entity>(node);
        at != nullptr && at->name == "Half")
      halfway = at;
  CHECK(halfway != nullptr && halfway->features.size() == 1);
  if (halfway != nullptr && halfway->features.size() == 1)
    CHECK(halfway->features[0]->type.get() == e);
}

}  // namespace

void run() {
  a_cycle_closed_in_another_document_is_an_error_in_both();
  a_cycle_through_an_untouched_document_is_an_error();
  a_cycle_closed_two_documents_away_is_an_error_at_the_start();
  deep_packages_name_their_types_at_every_level();
}

}  // namespace cross_document

namespace validation_acceptor {

namespace {

struct CountingGrammar final : cursiv::Grammar {
  mutable std::size_t writes = 0;
  mutable std::size_t literals = 0;
  cursiv::CancellationTokenSource* cancelOnFirstWrite = nullptr;

  bool recordWrites(const cursiv::CstNode& node,
                    std::string_view feature) const noexcept override {
    if (++writes == 1 && cancelOnFirstWrite) cancelOnFirstWrite->request_stop();
    return ((feature == "items" || feature == "self") && node.element() < 3) ||
           (feature == "x" && node.element() == 2);
  }
  bool recordFills(const cursiv::CstNode& node,
                   std::string_view feature) const noexcept override {
    return feature == "self" && node.element() == 3;
  }
  std::string_view recordRule(const cursiv::CstNode&) const noexcept override {
    return {};
  }
  std::string_view recordProperty(
      const cursiv::CstNode&) const noexcept override {
    return {};
  }
  std::span<const std::string_view> terminalSpellings(
      std::uint16_t) const noexcept override {
    return {};
  }
  std::string_view terminalName(std::uint16_t) const noexcept override {
    return {};
  }
  std::string_view terminalDoc(std::uint16_t) const noexcept override {
    return {};
  }
  std::string_view spellingDoc(std::string_view) const noexcept override {
    return {};
  }
  bool spellingFolds(std::string_view) const noexcept override { return false; }
  std::string_view recordDoc(const cursiv::CstNode&) const noexcept override {
    return {};
  }
  bool recordIsDataRule(const cursiv::CstNode&) const noexcept override {
    return false;
  }
  bool recordIsLiteral(const cursiv::CstNode&) const noexcept override {
    ++literals;
    return true;
  }
};

std::string repeated_pairs(std::size_t pairs) {
  std::string text(pairs * 2, 'x');
  for (std::size_t i = 1; i < text.size(); i += 2) text[i] = 'y';
  return text;
}

struct Fixture {
  CountingGrammar grammar;
  cursiv::AstNode first;
  cursiv::AstNode second;
  cursiv::AstNode root;
  cursiv::Document document;

  explicit Fixture(std::uint32_t pairs)
      : document(cursiv::TextDocument::create("file:///anchors", "anchors", 0,
                                              repeated_pairs(pairs * 2))) {
    cursiv::Cst cst(document.textDocument().getText());
    cursiv::CstRun& run = cursiv::CstBuilder(cst).stream();
    const auto fill = [&](cursiv::AstNode& node, std::uint32_t begin) {
      for (std::uint32_t i = 0; i < pairs * 2; ++i)
        run.leaf(begin + i, begin + i + 1, i % 2 + 1);
      node.cstNodeId = run.records();
      run.close(begin, begin + pairs * 2, pairs * 2 + 1, 3);
      node.parent = &root;
    };
    fill(first, 0);
    fill(second, pairs * 2);
    root.cstNodeId = run.records();
    run.close(0, pairs * 4, root.cstNodeId + 1, 3);
    root.parent = &document;
    cursiv::ParseResult parsed(std::move(cst));
    parsed.value = &root;
    parsed.bindGrammar(grammar);
    document.parseResult = std::move(parsed);
  }
};

void check_span(std::optional<cursiv::TextRange> span, std::uint32_t begin,
                std::uint32_t end) {
  CHECK(span.has_value());
  if (span.has_value()) {
    CHECK(span->begin == begin);
    CHECK(span->end == end);
  }
}

void property_lookup_polls_during_a_long_walk() {
  cursiv::CancellationTokenSource source;
  Fixture fixture(1024);
  fixture.grammar.cancelOnFirstWrite = &source;
  const auto lookup = [&] {
    (void)cursiv::findNodesForProperty(fixture.first, "items",
                                       source.get_token(), &fixture.document);
  };
  CHECK(support::throws<cursiv::OperationCancelled>(lookup));
  const auto visited = fixture.grammar.writes;
  CHECK(visited > 1 && visited < fixture.first.cstNodeId);
  CHECK(support::throws<cursiv::OperationCancelled>(lookup));
  CHECK(fixture.grammar.writes == visited);
}

void indexed_anchors_reuse_their_collections() {
  const auto discard = [](cursiv::Diagnostic&&) {};
  for (const std::uint32_t pairs : {128u, 1024u}) {
    Fixture fixture(pairs);
    cursiv::ValidationAcceptor accept(discard, fixture.document, "anchors");
    for (std::uint32_t i = 0; i < pairs; ++i) {
      check_span(accept.propertySpan(fixture.first, "items", i), i, i + 1);
      check_span(accept.keywordSpan(fixture.first, "x", i), i * 2, i * 2 + 1);
    }
    CHECK(fixture.grammar.writes <= pairs * 4);
    CHECK(fixture.grammar.literals <= pairs * 2);
    check_span(accept.propertySpan(fixture.first, "items", pairs * 4),
               pairs * 2 - 1, pairs * 2);
    check_span(accept.keywordSpan(fixture.first, "x", pairs * 4), pairs * 2 - 2,
               pairs * 2 - 1);
  }
}

void cached_anchors_keep_their_name_and_kind() {
  Fixture fixture(8);
  const auto discard = [](cursiv::Diagnostic&&) {};
  cursiv::ValidationAcceptor accept(discard, fixture.document, "anchors");
  std::string name = "items";
  check_span(accept.propertySpan(fixture.first, name, 1), 1, 2);
  const auto calls = fixture.grammar.writes;
  name.assign("other");
  check_span(accept.propertySpan(fixture.first, "items", 2), 2, 3);
  CHECK(fixture.grammar.writes == calls);
  check_span(accept.propertySpan(fixture.first, "x", 1), 3, 4);
  check_span(accept.keywordSpan(fixture.first, "x", 1), 2, 3);
  check_span(accept.propertySpan(fixture.first, "x", 0), 1, 2);
  check_span(accept.keywordSpan(fixture.first, "x", 0), 0, 1);
  check_span(accept.propertySpan(fixture.first, "self", 1), 0, 1);
  check_span(accept.propertySpan(fixture.first, "self", 0), 0, 16);
}

void switching_nodes_and_missing_anchors_preserve_ranges() {
  Fixture fixture(8);
  std::vector<cursiv::Diagnostic> diagnostics;
  const auto collect = [&](cursiv::Diagnostic&& diagnostic) {
    diagnostics.push_back(std::move(diagnostic));
  };
  cursiv::ValidationAcceptor accept(collect, fixture.document, "anchors");
  check_span(accept.propertySpan(fixture.first, "items", 1), 1, 2);
  check_span(accept.propertySpan(fixture.second, "items", 1), 17, 18);
  check_span(accept.propertySpan(fixture.first, "items", 1), 1, 2);
  CHECK(!accept.propertySpan(fixture.first, "missing", 1).has_value());
  const auto calls = fixture.grammar.writes;
  CHECK(!accept.propertySpan(fixture.first, "missing", 5).has_value());
  CHECK(fixture.grammar.writes == calls);
  CHECK(!accept.keywordSpan(fixture.first, "missing", 5).has_value());
  CHECK(!accept.keywordSpan(fixture.first, "missing", 0).has_value());
  cursiv::AstNode detached;
  CHECK(!accept.propertySpan(detached, "items", 1).has_value());
  CHECK(!accept.keywordSpan(detached, "x", 1).has_value());
  // A missing anchor keeps the range the builder had: the node's own, or the
  // one it was given.
  accept.error(fixture.first, "on the node").keyword("missing");
  accept.error(fixture.first, "chosen").range({3, 4}).keyword("missing");
  accept.error(fixture.first, "chosen").range({3, 4}).keyword("missing", 2);
  CHECK(diagnostics.size() == 3);
  if (diagnostics.size() != 3) return;
  CHECK(diagnostics[0].range.begin == 0 && diagnostics[0].range.end == 16);
  CHECK(diagnostics[1].range.begin == 3 && diagnostics[1].range.end == 4);
  CHECK(diagnostics[2].range.begin == 3 && diagnostics[2].range.end == 4);
}

void related_nodes_use_their_own_documents_cst() {
  Fixture source(2);
  Fixture target(8);
  std::vector<cursiv::Diagnostic> diagnostics;
  const auto collect = [&](cursiv::Diagnostic&& diagnostic) {
    diagnostics.push_back(std::move(diagnostic));
  };
  cursiv::ValidationAcceptor accept(collect, source.document, "anchors");
  check_span(accept.spanOf(target.second), 16, 32);
  accept.error(source.first, "duplicate")
      .relatedInformation(target.second, "other declaration", "file:///other")
      .relatedInformation(
          {{"file:///a", "first", {2, 3}}, {"file:///b", "second", {4, 5}}});
  CHECK(diagnostics.size() == 1);
  const auto& rows = diagnostics.front().details.read().relatedInformation;
  CHECK(rows.size() == 3);
  CHECK(rows.back().message == "second");
  const auto& related = rows.front();
  CHECK(related.uri == "file:///other");
  CHECK(related.range.begin == 16 && related.range.end == 32);
  check_span(accept.propertySpan(target.second, "items", 1), 17, 18);
  check_span(accept.keywordSpan(target.second, "x", 1), 18, 19);
  accept.error(target.second, "foreign name").keyword("x");
  CHECK(diagnostics.back().range.begin == 16 &&
        diagnostics.back().range.end == 17);
}

void anchor_caches_distinguish_documents_with_the_same_node_ids() {
  Fixture source(8);
  Fixture target(8);
  const auto discard = [](cursiv::Diagnostic&&) {};
  cursiv::ValidationAcceptor accept(discard, source.document, "anchors");
  CHECK(source.first.cstNodeId == target.first.cstNodeId);
  check_span(accept.propertySpan(source.first, "items", 1), 1, 2);
  CHECK(target.grammar.writes == 0);
  check_span(accept.propertySpan(target.first, "items", 1), 1, 2);
  CHECK(target.grammar.writes > 0);
}

void moved_builder_keeps_its_owned_message_and_emits_once() {
  Fixture fixture(2);
  std::vector<cursiv::Diagnostic> diagnostics;
  const auto collect = [&](cursiv::Diagnostic&& diagnostic) {
    diagnostics.push_back(std::move(diagnostic));
  };
  cursiv::ValidationAcceptor accept(collect, fixture.document, "owned");
  const std::string expected(80, 'm');
  {
    auto pending = [&] {
      std::string message = expected;
      return accept.warning(fixture.first, std::move(message));
    }();
    {
      auto moved = std::move(pending);
      moved.range({2, 4}).code("moved");
      CHECK(diagnostics.empty());
    }
    CHECK(diagnostics.size() == 1);
  }
  CHECK(diagnostics.size() == 1);
  if (diagnostics.size() != 1) return;
  CHECK(diagnostics.front().message == expected);
  CHECK(diagnostics.front().severity == cursiv::DiagnosticSeverity::Warning);
  CHECK(diagnostics.front().range.begin == 2);
  CHECK(diagnostics.front().range.end == 4);
  CHECK(diagnostics.front().code == "moved");
  CHECK(diagnostics.front().source == "owned");

  std::string borrowed = expected;
  {
    auto pending = accept.information({1, 2}, borrowed);
    CHECK(borrowed == expected);
    borrowed.clear();
  }
  CHECK(diagnostics.size() == 2 && diagnostics.back().message == expected);
}

void assigning_an_enriched_builder_emits_each_pending_value_once() {
  Fixture fixture(2);
  std::vector<cursiv::Diagnostic> diagnostics;
  const auto collect = [&](cursiv::Diagnostic&& diagnostic) {
    diagnostics.push_back(std::move(diagnostic));
  };
  cursiv::ValidationAcceptor accept(collect, fixture.document, "moves");
  const std::string message(80, 'm');
  const std::string description(80, 'd');
  const std::string related(80, 'r');
  const std::string payload(80, 'p');
  {
    auto pending =
        accept.warning(cursiv::TextRange{6, 4}, std::string(message));
    pending.code("enriched", std::string_view(description))
        .tags({cursiv::DiagnosticTag::Unnecessary,
               cursiv::DiagnosticTag::Deprecated})
        .relatedInformation(cursiv::TextRange{1, 3}, related, "file:///related")
        .data(cursiv::JsonValue(payload));
    auto previous = accept.error({1, 2}, {"previous!", 8});
    previous.code("first", description).code(std::int64_t{7});
    previous = std::move(pending);
    CHECK(diagnostics.size() == 1);
    if (diagnostics.size() != 1) return;
    CHECK(diagnostics.front().message == "previous");
    CHECK(diagnostics.front().code == std::int64_t{7});
    CHECK(!diagnostics.front().details.read().codeDescription);
    auto moved = std::move(previous);
    auto& same = moved;
    moved = std::move(same);
    CHECK(diagnostics.size() == 1);
  }
  CHECK(diagnostics.size() == 2);
  if (diagnostics.size() != 2) return;
  const auto& next = diagnostics.back();
  CHECK(next.message == message);
  CHECK(next.severity == cursiv::DiagnosticSeverity::Warning);
  CHECK(next.range.begin == 6 && next.range.end == 6);
  CHECK(next.source == "moves");
  CHECK(next.code == "enriched");
  const auto& details = next.details.read();
  CHECK(details.codeDescription == description);
  const std::vector<cursiv::DiagnosticTag> tags{
      cursiv::DiagnosticTag::Unnecessary, cursiv::DiagnosticTag::Deprecated};
  CHECK(details.tags == tags);
  CHECK(details.relatedInformation.size() == 1);
  if (details.relatedInformation.size() == 1) {
    const auto& other = details.relatedInformation.front();
    CHECK(other.uri == "file:///related");
    CHECK(other.message == related);
    CHECK(other.range.begin == 1 && other.range.end == 3);
  }
  CHECK(details.data && details.data->isString() &&
        details.data->string() == payload);

  auto copy = next;
  copy.details.edit().tags.clear();
  CHECK(details.tags == tags);
  CHECK(copy.details.read().tags.empty());
  copy = next;
  setDataCode(copy, "replacement");
  CHECK(dataCode(copy) == "replacement");
  CHECK(details.data && details.data->isString());
  copy = cursiv::Diagnostic{};
  CHECK(!copy.details.read().data);
  CHECK(copy.details.read().relatedInformation.empty());
}

void completed_batches_keep_their_storage_and_source() {
  Fixture fixture(2);
  cursiv::ValidationAcceptor::Batches batches(3), collected;
  batches.front().emplace_back().source = "worker";
  batches.back().emplace_back();
  const auto* first = batches.front().data();
  const auto* last = batches.back().data();
  const auto unexpected = [](cursiv::Diagnostic&&) { CHECK(false); };
  cursiv::ValidationAcceptor bulk(unexpected, fixture.document, "outer",
                                  &collected);
  bulk.acceptBatches(std::move(batches));
  CHECK(collected.size() == 2);
  if (collected.size() != 2) return;
  CHECK(collected.front().data() == first);
  CHECK(collected.back().data() == last);

  std::vector<std::string_view> sources;
  const auto keep = [&](cursiv::Diagnostic&& d) {
    sources.push_back(d.source);
  };
  cursiv::ValidationAcceptor single(keep, fixture.document, "outer");
  single.acceptBatches(std::move(collected));
  CHECK((sources == std::vector<std::string_view>{"worker", ""}));
}

void throwing_sinks_are_not_retried_after_builder_moves() {
  Fixture fixture(2);
  unsigned emitted = 0;
  const auto fail = [&](cursiv::Diagnostic&&) {
    ++emitted;
    throw std::runtime_error("sink failed");
  };
  cursiv::ValidationAcceptor accept(fail, fixture.document, "throwing");
  {
    auto pending = accept.warning(fixture.first, "new");
    auto previous = accept.error(fixture.first, "previous");
    previous = std::move(pending);
    CHECK(emitted == 1);
  }
  CHECK(emitted == 2);
  try {
    auto pending = accept.hint(fixture.first, "during unwinding");
    throw std::runtime_error("check failed");
  } catch (const std::runtime_error& failure) {
    CHECK(std::string_view(failure.what()) == "check failed");
  }
  CHECK(emitted == 3);
}

}  // namespace

void run() {
  property_lookup_polls_during_a_long_walk();
  indexed_anchors_reuse_their_collections();
  cached_anchors_keep_their_name_and_kind();
  switching_nodes_and_missing_anchors_preserve_ranges();
  related_nodes_use_their_own_documents_cst();
  anchor_caches_distinguish_documents_with_the_same_node_ids();
  moved_builder_keeps_its_owned_message_and_emits_once();
  assigning_an_enriched_builder_emits_each_pending_value_once();
  completed_batches_keep_their_storage_and_source();
  throwing_sinks_are_not_retried_after_builder_moves();
}

}  // namespace validation_acceptor

// The `deleted` repair messages: an extra space that quotes to nothing still
// names the expectation, a deleted token that is the expectation is named once,
// and a refused indentation is reported as one.
namespace parser_error_messages {

namespace {

// Without a requested kind, use the first repair.
std::string message_for(const cursiv::Parser& engine, std::string_view text,
                        std::optional<cursiv::DiagnosticKind> kind) {
  const cursiv::ParseResult result = engine.parse(text, cursiv::kNoCancel);
  for (const cursiv::ParseDiagnostic& d : result.cst().diagnostics()) {
    if (kind && d.kind != *kind) continue;
    return cursiv::DefaultParserErrorMessageProvider{}.buildMessage(
        engine.getGrammar(), d, text);
  }
  return {};
}

// The sentence of a deletion over [begin, end) of `text`.
std::string deleted_over(std::string_view text, cursiv::TextOffset begin,
                         cursiv::TextOffset end, bool mixedIndent = false) {
  const auto engine = tmsg::generated::MessageG::createParser();
  cursiv::ParseDiagnostic d;
  d.kind = cursiv::DiagnosticKind::Deleted;
  d.mixedIndent = mixedIndent;
  d.begin = begin;
  d.end = end;
  return cursiv::DefaultParserErrorMessageProvider{}.buildMessage(
      engine->getGrammar(), d, text);
}

void a_tight_region_deletion_still_names_the_expectation() {
  const std::unique_ptr<cursiv::Parser> engine =
      tmsg::generated::MessageG::createParser();
  const std::string message =
      message_for(*engine, "[a ]", cursiv::DiagnosticKind::Deleted);
  CHECK(!message.empty());
  CHECK(message != "Syntax error");
  CHECK(message == "Expecting ']'.");
}

void a_repair_reports_a_bound_that_stops_competing_readings() {
  const auto engine = tmsg::generated::MessageG::createParser();
  for (const unsigned count : {8u, 1500u}) {
    std::string text = "series:0";
    for (unsigned i = 1; i < count; ++i) text += ",1";
    text += '.';
    const auto parsed = engine->parse(text, cursiv::kNoCancel);
    const auto bounded =
        std::ranges::find(parsed.diagnostics, cursiv::DiagnosticKind::Bounded,
                          &cursiv::ParseDiagnostic::kind);
    CHECK((bounded != parsed.diagnostics.end()) == (count == 1500));
    if (bounded != parsed.diagnostics.end()) CHECK(bounded->begin == 7);
  }
}

// One refusal where an operand is expected: the sentence names the fault once,
// never echoing the token back as what it expects.
void an_unwound_token_matching_the_expectation_is_not_echoed_twice() {
  const std::unique_ptr<cursiv::Parser> engine =
      tmsg::generated::MessageG::createParser();
  const std::string message = message_for(*engine, "1 + ;", std::nullopt);
  CHECK(!message.empty());
  CHECK(message != "Syntax error");
  CHECK(message.find("expecting '+'") == std::string::npos);
  CHECK(message == "Expecting NUM.");
}

// A terminal spelled by words is not named when the found text is one of them.
void a_token_spelled_by_a_named_terminal_is_not_echoed() {
  namespace g = tmsg::generated::MessageG;
  const auto engine = g::createParser();
  const auto& grammar = engine->getGrammar();
  cursiv::ParseDiagnostic d;
  d.kind = cursiv::DiagnosticKind::Deleted;
  d.begin = 6;
  d.end = 7;
  for (std::uint16_t t = 0; t < g::kTables.terminalCount; ++t)
    if (grammar.terminalName(t) == "SIGN") d.element = t;
  CHECK(grammar.terminalName(d.element) == "SIGN");
  const cursiv::DefaultParserErrorMessageProvider messages;
  CHECK(messages.buildMessage(grammar, d, "sign: < > ;") == "Unexpected '<'.");
  // Past the spellings a message names, and in another letter case.
  CHECK(messages.buildMessage(grammar, d, "sign: ~ ;") == "Unexpected '~'.");
  d.end = 9;
  CHECK(messages.buildMessage(grammar, d, "sign: SGN ;") ==
        "Unexpected 'SGN'.");
}

// Past 24 bytes the quote is cut back to a lead byte, never through a
// multi-byte character's continuation bytes.
void a_long_deletion_does_not_split_a_multibyte_character() {
  const std::string over = std::string(23, 'a') +
                           "\xC3\xA9"
                           "bbb";
  CHECK(deleted_over(over, 0, over.size()) ==
        "Unexpected '" + std::string(23, 'a') + "...'.");
}

void quotes_trim_before_shortening_and_flatten_line_breaks() {
  const std::string_view breaks = " \t\r\na\nb\tc\rd\fe\vf  \n";
  CHECK(deleted_over(breaks, 0, breaks.size()) == "Unexpected 'a b c d e f'.");
  const std::string tail = "short" + std::string(100000, ' ');
  CHECK(deleted_over(tail, 0, tail.size()) == "Unexpected 'short'.");
  const std::string blanks = "x" + std::string(100000, ' ');
  CHECK(deleted_over(blanks, 1, blanks.size()) == "Syntax error");
}

// The blanks a line starts with, or the point before them where a dropped
// indent took no byte: whatever they are made of, the indentation is what was
// refused, never the token behind it. Blanks inside a line are no indentation.
void a_refused_indentation_says_so() {
  CHECK(deleted_over("a:\n    b\n  c\n", 9, 9) == "Unexpected indentation.");
  CHECK(deleted_over("a:\n  b\n\f  c\n", 7, 8) == "Unexpected indentation.");
  CHECK(deleted_over("a:\n  b\n\f   c\n", 8, 11) == "Unexpected indentation.");
  CHECK(deleted_over("  a\n", 0, 2) == "Unexpected indentation.");
  CHECK(deleted_over("a  b\n", 1, 3) == "Syntax error");
  CHECK(deleted_over("a\n  b\n", 2, 5) != "Unexpected indentation.");
}

// Whether a deletion takes a line's indentation is read from the blanks before
// it, not from the whole line: many deletions on one long line stay linear.
void deletions_on_one_long_line_are_worded_in_linear_time() {
  const auto engine = tmsg::generated::MessageG::createParser();
  constexpr std::size_t kGap = std::size_t{1} << 14;
  const std::string line(kGap << 10, 'a');
  const cursiv::DefaultParserErrorMessageProvider words;
  cursiv::ParseDiagnostic d;
  d.kind = cursiv::DiagnosticKind::Deleted;
  std::size_t worded = 0;
  const auto begin = std::chrono::steady_clock::now();
  for (std::size_t at = 0; at < line.size(); at += kGap) {
    d.begin = static_cast<cursiv::TextOffset>(at);
    d.end = d.begin + 1;
    if (words.buildMessage(engine->getGrammar(), d, line) == "Unexpected 'a'.")
      ++worded;
  }
  CHECK(std::chrono::steady_clock::now() - begin < std::chrono::seconds(1));
  CHECK(worded == line.size() / kGap);
}

// A deletion the parser marks as a tab against a space says so, whatever else
// it took: the one cause a reader cannot see. The text alone never says it.
void a_tab_and_space_mix_says_so() {
  const std::string mixed =
      "Unexpected indentation: this line mixes tabs and spaces differently "
      "from the lines above.";
  CHECK(deleted_over("a:\n\tb\n    c\n", 6, 10, true) == mixed);
  CHECK(deleted_over("a:\n\tb\n    c\n", 6, 11, true) == mixed);
  CHECK(deleted_over("a:\n\tb\n    c\n", 6, 10) == "Unexpected indentation.");
}

// The end of input is named in words, never by its table name.
void the_end_of_input_is_named_in_words() {
  const auto engine = tmsg::generated::MessageG::createParser();
  cursiv::ParseDiagnostic d;
  d.kind = cursiv::DiagnosticKind::Inserted;
  d.element = 0;
  CHECK(cursiv::DefaultParserErrorMessageProvider{}.buildMessage(
            engine->getGrammar(), d, "1;") == "Expecting end of input.");
}

}  // namespace

void run() {
  a_tight_region_deletion_still_names_the_expectation();
  a_repair_reports_a_bound_that_stops_competing_readings();
  an_unwound_token_matching_the_expectation_is_not_echoed_twice();
  a_token_spelled_by_a_named_terminal_is_not_echoed();
  a_long_deletion_does_not_split_a_multibyte_character();
  quotes_trim_before_shortening_and_flatten_line_breaks();
  a_refused_indentation_says_so();
  deletions_on_one_long_line_are_worded_in_linear_time();
  a_tab_and_space_mix_says_so();
  the_end_of_input_is_named_in_words();
}

}  // namespace parser_error_messages

int main() {
  document_validator::run();
  cross_document::run();
  validation_acceptor::run();
  parser_error_messages::run();
  return cursiv::test::report("validation");
}
