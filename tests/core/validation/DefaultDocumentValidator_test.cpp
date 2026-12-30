// The validation pass: which checks run (filing, categories, `kBuiltIn`
// reserved), the document hooks, what a crashing check costs, and the
// built-in half end to end.

#include "cursiv/validation/DefaultDocumentValidator.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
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
#include "cursiv/services/CoreLanguage.hpp"
#include "cursiv/services/CoreServices.hpp"
#include "cursiv/services/SharedCoreServices.hpp"
#include "cursiv/syntax-tree/AstNode.hpp"
#include "cursiv/syntax-tree/Cst.hpp"
#include "cursiv/syntax-tree/DefaultAstReflection.hpp"
#include "cursiv/syntax-tree/ParseDiagnostic.hpp"
#include "cursiv/syntax-tree/ParseResult.hpp"
#include "cursiv/syntax-tree/ReferenceInfo.hpp"
#include "cursiv/syntax-tree/SourceTranslation.hpp"
#include "cursiv/text/TextRange.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/utils/FunctionRef.hpp"
#include "cursiv/utils/JsonValue.hpp"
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
#include "cursiv/workspace/Documents.hpp"
#include "support/Slowdown.hpp"
#include "support/Throws.hpp"
#include "support/UnicodeEscapeTranslator.hpp"
#include "support/WorkspaceWorld.hpp"
#include "workspace/core/ast.hpp"
#include "ws/generated/Workspace/Table.hpp"

namespace {
constexpr std::size_t kWorkerCounts[] = {0, 1, 4};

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

  cursiv::Document* add(std::string_view uri, std::string_view text) const {
    return support::add(shared, uri, std::string(text));
  }
  cursiv::Document* build(std::string_view uri, std::string_view text) const {
    return support::built(shared, uri, std::string(text));
  }
  // Built without the validating phase: the pass a test asks for is the only
  // one that runs.
  cursiv::Document* linked(std::string_view text) const {
    cursiv::Document* const set[] = {add("file:///a.ws", text)};
    shared.documentBuilder->build(set, cursiv::kNoCancel,
                                  {.validation = false});
    return set[0];
  }

  std::vector<cursiv::Diagnostic> validate(
      const cursiv::Document& document,
      const cursiv::ValidationOptions& options = {}) const {
    return language->documentValidator->validateDocument(
        document, cursiv::kNoCancel, options);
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
  const cursiv::Document* const document = world.linked(kSource);
  (void)world.validate(*document);
  CHECK(world.validator.typeFamily == 2);  // the DataType and the Entity
  CHECK(world.validator.exactType == 0);
  CHECK(world.validator.everyNode == 4);  // root, two types, one feature
}

void typed_checks_precede_generic_checks() {
  struct Checks {
    mutable std::string order;
    void any(const cursiv::AstNode& n, cursiv::ValidationAcceptor&) const {
      if (cursiv::ast_cast<ws::ast::Entity>(&n)) order += 'A';
    }
    void entity(const ws::ast::Entity&, cursiv::ValidationAcceptor&) const {
      order += 'B';
    }
  } checks;
  World world;
  CHECK(support::throws<cursiv::ValidationRegistrationError>(
      [&] { world.registry->registerExactChecks<&Checks::any>(checks); }));
  world.registry->registerChecks<&Checks::any, &Checks::entity, &Checks::any>(
      checks);
  (void)world.build("file:///a.ws", "entity A {}");
  CHECK(checks.order == "BAA");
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
    const cursiv::Document* const document = world.linked(kSource);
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
  const auto* document = world.linked(kSource);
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
  const auto* document = world.linked(kSource);
  CHECK(support::throws<cursiv::OperationCancelled>([&] {
    (void)world.language->documentValidator->validateDocument(
        *document, cancellation.get_token());
  }));
  CHECK(measured->optionsAsked == 1);
  CHECK(world.validator.everyNode == 0);
}

void nested_pruning_preserves_checks_on_siblings() {
  World world;
  auto validator = std::make_unique<SelectiveValidator>(*world.language);
  validator->skipUnderPackage = true;
  validator->skipEntity = true;
  const auto* measured = validator.get();
  world.language->documentValidator = std::move(validator);
  world.registry->registerChecks<&TestValidator::onEveryNode>(world.validator);
  const auto* document = world.linked(
      "datatype String package P { package Q { entity A { x : String } } "
      "datatype Hidden } entity B { y : String } package R { datatype T }");
  (void)world.validate(*document);
  CHECK(world.validator.everyNode == 5);  // root, String, P, y and R
  CHECK(measured->optionsAsked == 6);     // and B, nothing under P or R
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
  const cursiv::Document* const document = world.build("file:///a.ws", kSource);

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
  cursiv::Document* const document = world.build("file:///a.ws", kSource);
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
  const cursiv::Document* const document = world.build("file:///a.ws", kSource);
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
  const cursiv::Document* const document = world.build("file:///a.ws", kSource);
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
  const cursiv::Document* const document = world.linked(kSource);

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
  const cursiv::Document* const document = world.linked(kSource);

  const std::vector<cursiv::Diagnostic> diagnostics = world.validate(*document);
  CHECK(find_message(diagnostics, "a check broke") != nullptr);
  CHECK(find_message(diagnostics, "a hook broke") != nullptr);
  CHECK(find_code(diagnostics, cursiv::kValidationError) == nullptr);

  world.registry->registerAfterDocument([](const cursiv::Document&,
                                           cursiv::ValidationAcceptor&,
                                           const cursiv::CancellationToken&) {
    throw std::logic_error("hook after");
  });
  CHECK(support::throws<std::logic_error>(
      [&] { (void)world.validate(*document); }));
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
  const cursiv::Document* const document = world.linked(text);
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
      world.linked("datatype String\nentity A { x  String }\n");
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
  // A repaired text is no linking error.
  diagnostics = world.validate(*repaired, {.stopAfterLinkingErrors = true});
  CHECK(find_message(diagnostics, "entity seen") != nullptr);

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

// A language rewords or drops the diagnostic of one reference.
void a_language_rewords_or_drops_one_linking_error() {
  struct Hooked final : cursiv::DefaultDocumentValidator {
    using DefaultDocumentValidator::DefaultDocumentValidator;
    std::optional<cursiv::Diagnostic> linkingDiagnostic(
        const cursiv::ReferenceInfo& site, cursiv::LinkingErrorKind why,
        cursiv::TextRange range) const override {
      if (site.referenceText == "Dropped") return std::nullopt;
      auto diagnostic =
          DefaultDocumentValidator::linkingDiagnostic(site, why, range);
      if (diagnostic) diagnostic->message += " reworded";
      return diagnostic;
    }
  };
  World world;
  world.language->documentValidator = std::make_unique<Hooked>(*world.language);
  const cursiv::Document* const document =
      world.build("file:///a.ws", "entity A { x : Dropped y : Missing }\n");
  const std::vector<cursiv::Diagnostic> diagnostics = world.validate(*document);
  CHECK(diagnostics.size() == 1);
  if (diagnostics.size() != 1) return;
  CHECK(diagnostics.front().message.ends_with(" reworded"));
  CHECK(diagnostics.front().range.begin == 27);

  // A dropped error is none: it does not stop the checks.
  world.registry->registerChecks<&TestValidator::onEntity>(world.validator);
  const cursiv::Document* const dropped =
      world.build("file:///b.ws", "entity A { x : Dropped }\n");
  CHECK(find_message(world.validate(*dropped, {.stopAfterLinkingErrors = true}),
                     "entity seen") != nullptr);
}

// Related information about a node points to its name, in the validated
// document or in another one.
void related_information_points_to_the_name() {
  struct Checks {
    const cursiv::AstNode* other = nullptr;
    void entity(const ws::ast::Entity& node,
                cursiv::ValidationAcceptor& accept) const {
      accept.error(node, "seen")
          .relatedInformation(node, "here")
          .relatedInformation(*other, "there");
    }
  } checks;
  World world;
  const cursiv::Document* const other =
      world.build("file:///other.ws", "datatype D entity Other {}\n");
  for (cursiv::AstNode* node : other->parseResult.nodes())
    if (cursiv::ast_cast<ws::ast::Entity>(node) != nullptr) checks.other = node;
  CHECK(checks.other != nullptr);
  if (checks.other == nullptr) return;
  world.registry->registerChecks<&Checks::entity>(checks);
  const cursiv::Document* const document =
      world.build("file:///a.ws", "entity Name {}\n");
  const std::vector<cursiv::Diagnostic> diagnostics = world.validate(*document);
  const cursiv::Diagnostic* const seen = find_message(diagnostics, "seen");
  CHECK(seen != nullptr);
  if (seen == nullptr) return;
  const auto& rows = seen->details.read().relatedInformation;
  CHECK(rows.size() == 2);
  if (rows.size() != 2) return;
  CHECK(rows[0].uri.empty());
  CHECK(rows[0].range.begin == 7 && rows[0].range.end == 11);
  CHECK(rows[1].uri == "file:///other.ws");
  CHECK(rows[1].range.begin == 18 && rows[1].range.end == 23);

  // A name the text misses has no place: the whole node is shown.
  const cursiv::Document* const unnamed =
      world.build("file:///b.ws", "entity { }\n");
  const std::vector<cursiv::Diagnostic> found = world.validate(*unnamed);
  const cursiv::Diagnostic* const missing = find_message(found, "seen");
  CHECK(missing != nullptr);
  if (missing == nullptr) return;
  const cursiv::TextRange whole =
      missing->details.read().relatedInformation.front().range;
  CHECK(whole.begin == 0 && whole.end == 10);
}

// One diagnostic's spelling fixes, asked as a request of one.
std::vector<cursiv::detail::QuickFix> fixes_of(
    const cursiv::Document& document, const cursiv::Diagnostic& error) {
  const cursiv::Diagnostic* const one[] = {&error};
  unsigned spelt = 0;
  return cursiv::detail::spelling_actions(document, one, spelt,
                                          cursiv::kNoCancel)
      .front();
}

// The names the fixes would write, nearest first.
std::vector<std::string> names_in(
    const std::vector<cursiv::detail::QuickFix>& fixes) {
  std::vector<std::string> names;
  for (const cursiv::detail::QuickFix& fix : fixes)
    names.push_back(fix.newText);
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
    const std::vector<cursiv::detail::QuickFix> fixes = fixes_of(*near, *error);
    CHECK(!fixes.empty());
    if (fixes.empty()) return;
    CHECK(fixes[0].title == "Replace with 'String'");
    CHECK(fixes[0].range.begin == error->range.begin);
    CHECK(fixes[0].range.end == error->range.end);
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
// misspelt reference walks no scope for neighbours and attaches no fix; the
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
  CHECK(error->details.read().quickFixes.empty());
  CHECK(fixes_of(*document, *error).size() == 1);
  CHECK(scope->walks == 1);
}

// A lookup may miss a name its scope lists: that name is no fix for itself.
void a_name_is_not_offered_for_itself() {
  struct Missing final : cursiv::DefaultScopeProvider {
    using DefaultScopeProvider::DefaultScopeProvider;
    const cursiv::AstNodeDescription* getScopeEntry(
        const cursiv::ReferenceInfo&, std::string_view) const override {
      return nullptr;
    }
  };
  World world;
  world.language->scopeProvider = std::make_unique<Missing>(*world.language);
  const cursiv::Document* const document =
      world.build("file:///a.ws",
                  "datatype String\ndatatype Strin\nentity A { x : String }\n");
  const std::vector<cursiv::Diagnostic> diagnostics = world.validate(*document);
  CHECK(
      (spellings_of(*document, find_code(diagnostics, cursiv::kLinkingError)) ==
       std::vector<std::string>{"Strin"}));
}

// A name written between quotes keeps them.
void a_quoted_reference_keeps_its_quotes() {
  struct Unquoting final : cursiv::SourceTranslator {
    void translate(std::string_view /*uri*/, std::string_view source,
                   cursiv::SourceTranslation& out,
                   const cursiv::CancellationToken& /*token*/) const override {
      const std::size_t open = source.find('`');
      const std::size_t close = source.rfind('`');
      out.replace(open, close + 1, source.substr(open + 1, close - open - 1));
    }
  };
  World world;
  world.language->sourceTranslator = std::make_unique<Unquoting>();
  const std::string text = "datatype String\nentity A { x : `Strng` }\n";
  const cursiv::Document* const document = world.build("file:///a.ws", text);
  const cursiv::Diagnostic* const error =
      find_code(document->diagnostics, cursiv::kLinkingError);
  CHECK(error != nullptr && error->range.end - error->range.begin == 7);
  if (error == nullptr) return;
  const auto fixes = fixes_of(*document, *error);
  CHECK(fixes.size() == 1);
  for (const cursiv::detail::QuickFix& fix : fixes) {
    CHECK(fix.newText == "String");
    CHECK(text.substr(fix.range.begin, fix.range.end - fix.range.begin) ==
          "Strng");
  }
}

// A name that the source spells otherwise, with an escape here, gets no fix:
// what to write around the new name is unknown.
void a_name_spelt_otherwise_in_the_source_has_no_fix() {
  World world;
  world.language->sourceTranslator =
      std::make_unique<support::UnicodeEscapeTranslator>();
  const cursiv::Document* const document = world.build(
      "file:///a.ws", "datatype String\nentity A { x : Str\\u006Eg }\n");
  const cursiv::Diagnostic* const error =
      find_code(document->diagnostics, cursiv::kLinkingError);
  CHECK(error != nullptr);
  if (error == nullptr) return;
  CHECK(error->message.find("'Strng'") != std::string::npos);
  CHECK(fixes_of(*document, *error).empty());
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
  for (const std::vector<cursiv::detail::QuickFix>& fixes :
       cursiv::detail::spelling_actions(*document, broken, spelt,
                                        cursiv::kNoCancel))
    if (!fixes.empty()) ++named;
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
  // Asks the stop, once it has one, at the first name it hands over.
  struct Stopping final : cursiv::DefaultScopeProvider {
    using DefaultScopeProvider::DefaultScopeProvider;
    using DefaultScopeProvider::visitScopeEntries;
    cursiv::CancellationTokenSource* stop = nullptr;
    bool visitScopeEntries(
        const cursiv::ReferenceInfo& context,
        cursiv::FunctionRef<bool(const cursiv::AstNodeDescription&)> visitor)
        const override {
      return DefaultScopeProvider::visitScopeEntries(
          context, [&](const cursiv::AstNodeDescription& entry) {
            if (stop != nullptr) stop->request_stop();
            return visitor(entry);
          });
    }
  };
  World world;
  auto stopping = std::make_unique<Stopping>(*world.language);
  Stopping* const scope = stopping.get();
  world.language->scopeProvider = std::move(stopping);
  const cursiv::Document* const document =
      world.build("file:///s.ws", "datatype String\nentity E { f : Strng }\n");
  const cursiv::Diagnostic* const error =
      find_code(document->diagnostics, cursiv::kLinkingError);
  CHECK(error != nullptr);
  if (error == nullptr) return;
  const cursiv::Diagnostic* const one[] = {error};
  cursiv::CancellationTokenSource stop;
  scope->stop = &stop;
  unsigned spelt = 0;
  CHECK(support::throws<cursiv::OperationCancelled>([&] {
    (void)cursiv::detail::spelling_actions(*document, one, spelt,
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
  const cursiv::Document* const document = world.build("file:///a.ws", kSource);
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
// fix, so the repair carries none.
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
  CHECK(repaired->details.read().quickFixes.empty());
}

// A construct given up keeps the text it read: its fix writes the token it
// still needed after that text, and its message says so, never as a typo.
void a_given_up_construct_keeps_its_text() {
  World world;
  const cursiv::ParseResult colonless = world.language->parser->parse(
      "datatype String\nentity A { x  String }\n", cursiv::kNoCancel);
  CHECK(!colonless.diagnostics.empty());
  if (colonless.diagnostics.empty()) return;
  const std::string_view text = kSource;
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
    const std::vector<cursiv::detail::QuickFix>& fixes =
        repaired->details.read().quickFixes;
    CHECK(fixes.size() == 1);
    for (const cursiv::detail::QuickFix& fix : fixes) {
      CHECK(fix.title == "Insert ':'");
      CHECK(fix.range.begin == end);
      CHECK(fix.range.end == end);
    }
  }
}

// The build attaches its fixes to a repair, outside the data a client is sent,
// and applying one really fixes the document. The LSP provider's projection is
// in presentation.
void a_repairs_quick_fix_really_fixes() {
  for (const std::string text :
       {"datatype String\nentity A { x  String }\n",
        "datatype String\nentity A {}\nentity B  A {}\n", "String\n"}) {
    World world;
    const cursiv::Document* const document = world.build("file:///a.ws", text);
    const cursiv::Diagnostic* const repaired =
        find_code(document->diagnostics, cursiv::kParseRepaired);
    CHECK(repaired != nullptr);
    if (!repaired) return;
    const auto& details = repaired->details.read();
    CHECK(details.data && details.data->object().size() == 1);
    CHECK(!details.quickFixes.empty());
    if (details.quickFixes.empty()) return;

    const cursiv::detail::QuickFix& fix = details.quickFixes.front();
    std::string fixed = text;
    fixed.replace(fix.range.begin, fix.range.end - fix.range.begin,
                  fix.newText);
    const cursiv::ParseResult reparsed =
        world.language->parser->parse(fixed, cursiv::kNoCancel);
    CHECK(static_cast<bool>(reparsed) && reparsed.diagnostics.empty());
  }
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
    const cursiv::Document* const document = world.linked(text);
    CHECK(document->parseResult.nodes().size() > 1024);
    std::vector<cursiv::Diagnostic> diagnostics = world.validate(*document);
    constexpr std::size_t nodeDiagnostics = 1 + 3 * 1024;
    constexpr std::size_t total = 513 + nodeDiagnostics + 1;
    CHECK(diagnostics.size() == total);
    if (diagnostics.size() != total) return;
    CHECK(diagnostics[512].message == "before");
    CHECK(diagnostics[513 + 2 * 1024].message == "root");
    CHECK(diagnostics[513 + 2 * 1024 + 1].message == "after");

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
  CHECK(std::chrono::steady_clock::now() - begin <
        std::chrono::seconds(support::kSlowdown));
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
  std::string text = "datatype String\npackage P { datatype Hidden }\n";
  for (std::size_t i = 0; i < 1024; ++i)
    text += "entity E" + std::to_string(i) + " { x : String }\n";
  for (const auto workers : kWorkerCounts) {
    World world;
    world.shared.taskScheduler =
        std::make_unique<cursiv::TaskScheduler>(workers);
    auto validator = std::make_unique<SelectiveValidator>(*world.language);
    validator->skipEntity = true;
    validator->skipUnderPackage = true;
    world.language->documentValidator = std::move(validator);
    world.registry->registerChecks<&Check::onNode>(check);
    const cursiv::Document* const document = world.linked(text);
    CHECK(world.validate(*document).size() ==
          3 + 1024);  // the root, String, P and the features
  }
}

}  // namespace

int main() {
  the_validator_hooks_take_effect();
  absent_categories_skip_the_node_walk();
  a_large_walk_honours_the_node_options();
  node_options_are_interruptible();
  nested_pruning_preserves_checks_on_siblings();
  dispatch_follows_the_family_and_exact_stays_exact();
  typed_checks_precede_generic_checks();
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
  a_language_rewords_or_drops_one_linking_error();
  related_information_points_to_the_name();
  a_misspelt_reference_offers_its_neighbours();
  the_validation_looks_up_no_neighbour();
  a_name_is_not_offered_for_itself();
  a_quoted_reference_keeps_its_quotes();
  a_name_spelt_otherwise_in_the_source_has_no_fix();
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
  return cursiv::test::report("DefaultDocumentValidator_test");
}
