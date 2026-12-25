#pragma once

#include <algorithm>
#include <concepts>
#include <cstddef>
#include <exception>
#include <functional>
#include <memory>
#include <span>
#include <stdexcept>
#include <string_view>
#include <utility>

#include "cursiv/syntax-tree/AstNode.hpp"
#include "cursiv/syntax-tree/OwnedNodes.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/utils/typelist.hpp"
#include "cursiv/validation/ValidationAcceptor.hpp"
#include "cursiv/validation/ValidationCategory.hpp"

// Which check runs on which node, and in which pass: a check is filed under a
// tag, read off its signature, and a category, given at registration. The
// shape is checked at compile time; the type and category at registration.

namespace cursiv {

struct Document;

// One check, erased. The acceptor is non-const because that is the shape a
// discovered method takes, and bridging the two would need a `const_cast`.
using ValidationCheck = std::function<void(const AstNode&, ValidationAcceptor&,
                                           const CancellationToken&)>;

// A check of the whole document, such as duplicate names, run once per pass
// around the per-node walk with its state on its own stack. It also runs when
// the parse built no tree: `document.parseResult.value` may be null.
using DocumentCheck = std::function<void(const Document&, ValidationAcceptor&,
                                         const CancellationToken&)>;

// A hook declares its category at registration, as a per-node check does: the
// incremental build must know which pass it belongs to.
struct DocumentCheckEntry {
  const ValidationCategory* category = &kFast;
  DocumentCheck check;
};

// A registration the registry cannot honour. A throw, not an assert: the
// failure mode is a check that silently never runs, so the guard must survive
// `-DNDEBUG`.
class ValidationRegistrationError : public std::invalid_argument {
 public:
  using std::invalid_argument::invalid_argument;
};

// One discovered check, ready to be filed.
struct ValidationCheckRegistration {
  // The AST type it watches. Null is every node -- a check written over the
  // base, the one target no reflection can enumerate because a grammar's type
  // list does not contain it.
  const AstTypeTag* target = nullptr;
  // When set, the check runs only for nodes whose type is exactly `target`;
  // otherwise it runs for the subtypes too, which is what a check written over
  // a base means.
  bool exactTypeOnly = false;
  ValidationCheck check;

  // A plugin can also bind a method before it has a registry to file it in.
  template <auto Method, class V>
  [[nodiscard]] static ValidationCheckRegistration bind(
      V& validator, bool exactTypeOnly = false) {
    const auto bindCheck =
        [&]<class Owner, std::derived_from<AstNode> Node, class... Extra>(
            void (Owner::*)(const Node&, ValidationAcceptor&, Extra...)
                const) -> ValidationCheckRegistration
      requires std::derived_from<V, Owner> &&
               (sizeof...(Extra) == 0 ||
                std::same_as<TypeList<Extra...>,
                             TypeList<const CancellationToken&>>)
    {
      return {std::same_as<Node, AstNode> ? nullptr : &kAstTypeTag<Node>,
              exactTypeOnly,
              [held = std::addressof(std::as_const(validator))](
                  const AstNode& node, ValidationAcceptor& accept,
                  const CancellationToken& token) {
                const auto& typed =
                    *detail::ast_cast_unchecked<const Node>(&node);
                if constexpr (sizeof...(Extra) == 0)
                  (held->*Method)(typed, accept);
                else
                  (held->*Method)(typed, accept, token);
              }};
    };
    constexpr bool valid = requires { bindCheck(Method); };
    static_assert(
        valid,
        "a check must be void (const Node&, ValidationAcceptor&[, const "
        "CancellationToken&]) const");
    if constexpr (valid) return bindCheck(Method);
  }
};

// Which categories a pass runs. Empty is every one, which is what the build
// path passes: a document is not `Validated` until all its checks have run.
using ValidationCategories = std::span<const ValidationCategory* const>;

namespace detail {

// Whether a pass asked for `categories` runs `category`: naming none runs all.
[[nodiscard]] inline bool runs_category(
    ValidationCategories categories,
    const ValidationCategory* category) noexcept {
  return categories.empty() ||
         std::ranges::find(categories, category) != categories.end();
}

}  // namespace detail

class ValidationRegistry {
 public:
  virtual ~ValidationRegistry() noexcept = default;

  // Files one discovered check under `category`. Called at bootstrap, on one
  // thread; after that the registry is only read. A check runs on several
  // threads at once over a large document: it keeps its state on its stack.
  virtual void registerCheck(ValidationCheckRegistration,
                             const ValidationCategory* category = &kFast) = 0;

  // The validator must outlive the registry. Each typed method also
  // applies to subtypes of its declared node type.
  template <auto... Methods, class V>
    requires(sizeof...(Methods) > 0)
  void registerChecks(V& validator,
                      const ValidationCategory* category = &kFast) {
    (registerCheck(ValidationCheckRegistration::bind<Methods>(validator),
                   category),
     ...);
  }

  // Restrict each method to its declared type. The universal AstNode target
  // has no exact type in the grammar and is refused.
  template <auto... Methods, class V>
    requires(sizeof...(Methods) > 0)
  void registerExactChecks(V& validator,
                           const ValidationCategory* category = &kFast) {
    (registerCheck(ValidationCheckRegistration::bind<Methods>(validator, true),
                   category),
     ...);
  }

  // `kBuiltIn` is refused: it names the runtime's own half. Same rule as
  // `registerCheck`: registered once, on one thread, then only read.
  virtual void registerBeforeDocument(
      DocumentCheck, const ValidationCategory* category = &kFast) = 0;
  virtual void registerAfterDocument(
      DocumentCheck, const ValidationCategory* category = &kFast) = 0;
  // What was filed, in registration order, for the validator to run around
  // the walk.
  [[nodiscard]] virtual std::span<const DocumentCheckEntry> checksBefore()
      const noexcept = 0;
  [[nodiscard]] virtual std::span<const DocumentCheckEntry> checksAfter()
      const noexcept = 0;

  // For each node run typed checks first, then AstNode checks, each in
  // registration order. Concurrent runs have separate acceptors.
  virtual void runChecks(OwnedNodes nodes, ValidationAcceptor&,
                         ValidationCategories,
                         const CancellationToken&) const = 0;

  // What a check that threw becomes; a cancellation never comes here. By
  // default, an error "`context`: what it threw" on `node` (null for a document
  // check) or the document, and a warning to the sink. May rethrow `failure`.
  virtual void handleException(std::exception_ptr failure,
                               std::string_view context,
                               ValidationAcceptor& accept,
                               const AstNode* node) const = 0;

  // Number of node checks in the selection. An empty selection means all.
  [[nodiscard]] virtual std::size_t checkCount(
      ValidationCategories categories = {}) const noexcept = 0;

  // The category names in use, deduplicated, in first-registration order. What
  // a client is offered when it asks what it may ask for.
  [[nodiscard]] virtual std::span<const ValidationCategory* const> categories()
      const noexcept = 0;
};

}  // namespace cursiv
