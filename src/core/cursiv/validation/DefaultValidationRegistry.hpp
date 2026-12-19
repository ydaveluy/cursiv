#pragma once

#include <cstddef>
#include <exception>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include "cursiv/services/DefaultCoreService.hpp"
#include "cursiv/syntax-tree/AstNode.hpp"
#include "cursiv/syntax-tree/OwnedNodes.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/validation/ValidationAcceptor.hpp"
#include "cursiv/validation/ValidationCategory.hpp"
#include "cursiv/validation/ValidationRegistry.hpp"

// Built at registration: a check on a base is filed under every concrete type
// of its family, so a node's checks are one lookup on its tag. Checks are
// shared, not copied.

namespace cursiv {

struct CoreServices;

class DefaultValidationRegistry : public ValidationRegistry,
                                  protected DefaultCoreService {
 public:
  explicit DefaultValidationRegistry(const CoreServices& core) noexcept
      : DefaultCoreService(core) {}

  // Precondition: the language's `astReflection` is installed.
  void registerCheck(ValidationCheckRegistration,
                     const ValidationCategory* category) override;

  void registerBeforeDocument(DocumentCheck check,
                              const ValidationCategory* category) override {
    fileDocumentCheck(_before, std::move(check), category);
  }
  void registerAfterDocument(DocumentCheck check,
                             const ValidationCategory* category) override {
    fileDocumentCheck(_after, std::move(check), category);
  }
  [[nodiscard]] std::span<const DocumentCheckEntry> checksBefore()
      const noexcept override {
    return _before;
  }
  [[nodiscard]] std::span<const DocumentCheckEntry> checksAfter()
      const noexcept override {
    return _after;
  }

  void runChecks(OwnedNodes, ValidationAcceptor&, ValidationCategories,
                 const CancellationToken&) const override;

  void handleException(std::exception_ptr failure, std::string_view context,
                       ValidationAcceptor& accept,
                       const AstNode* node) const override;

  [[nodiscard]] std::size_t checkCount(
      ValidationCategories categories = {}) const noexcept override;
  [[nodiscard]] std::span<const ValidationCategory* const> categories()
      const noexcept override {
    return _categories;
  }

 private:
  struct Entry {
    const ValidationCategory* category;
    ValidationCheck check;
  };
  struct Row {
    const AstTypeTag* type = nullptr;
    std::vector<std::size_t> entries;
  };

  void recordCategory(const ValidationCategory* category);
  void fileDocumentCheck(std::vector<DocumentCheckEntry>& into,
                         DocumentCheck check,
                         const ValidationCategory* category);
  [[nodiscard]] std::size_t hashSlotOf(const AstTypeTag* type) const noexcept;
  // The slot holding `type`, or the empty one where it would go.
  [[nodiscard]] std::size_t slotOf(const AstTypeTag* type) const noexcept;
  [[nodiscard]] std::vector<std::size_t>& entriesOf(const AstTypeTag* type);
  // Open-addressed on the tag, power of two, at most a quarter full.
  std::vector<Row> _byType;
  std::size_t _typeMask = 0;
  std::size_t _typeCount = 0;
  // Every tag occupies its initial slot, so a single comparison suffices.
  bool _direct = false;
  // The checks no type filters -- those whose target is `cursiv::AstNode`.
  std::vector<std::size_t> _everyNode;
  // The document-level hooks, in registration order.
  std::vector<DocumentCheckEntry> _before;
  std::vector<DocumentCheckEntry> _after;
  // Each registration is stored once. Rows hold indices in registration order.
  std::vector<Entry> _checks;
  std::vector<const ValidationCategory*> _categories;
};

}  // namespace cursiv
