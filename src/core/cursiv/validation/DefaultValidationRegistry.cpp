#include "cursiv/validation/DefaultValidationRegistry.hpp"

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "cursiv/observability/ObservabilitySink.hpp"
#include "cursiv/services/CoreServices.hpp"
#include "cursiv/services/SharedCoreServices.hpp"
#include "cursiv/syntax-tree/AstNode.hpp"
#include "cursiv/syntax-tree/AstReflection.hpp"
#include "cursiv/text/TextOffset.hpp"
#include "cursiv/text/TextRange.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/utils/macros.hpp"
#include "cursiv/validation/Diagnostic.hpp"
#include "cursiv/validation/DocumentValidator.hpp"
#include "cursiv/validation/ValidationAcceptor.hpp"
#include "cursiv/validation/ValidationCategory.hpp"
#include "cursiv/validation/ValidationRegistry.hpp"
#include "cursiv/workspace/Document.hpp"

namespace cursiv {
namespace {

// Room for one more element, grown as `push_back` grows, so the push that
// follows cannot fail half-way through a registration.
template <class T>
void room_for_one(std::vector<T>& elements) {
  if (elements.size() == elements.capacity())
    elements.reserve(std::max<std::size_t>(2, elements.capacity() * 2));
}

// A check that throws becomes a diagnostic on its node, and the walk goes on.
// A cancellation goes straight through.
CURSIV_ALWAYS_INLINE inline void run_one(const ValidationRegistry& registry,
                                         const ValidationCheck& check,
                                         const AstNode& node,
                                         ValidationAcceptor& accept,
                                         const CancellationToken& token) {
  try {
    check(node, accept, token);
  } catch (const OperationCancelled&) {
    throw;
  } catch (...) {
    registry.handleException(std::current_exception(),
                             "An error occurred during validation", accept,
                             &node);
  }
}

}  // namespace

// What threw is read off `failure`; an exception that is no `std::exception`
// says so.
void DefaultValidationRegistry::handleException(std::exception_ptr failure,
                                                std::string_view context,
                                                ValidationAcceptor& accept,
                                                const AstNode* node) const {
  std::string what = "unknown exception";
  try {
    if (failure != nullptr) std::rethrow_exception(failure);
  } catch (const std::exception& thrown) {
    what = thrown.what();
  } catch (...) {  // NOLINT(bugprone-empty-catch): `what` already says it
  }
  const Document& document = accept.document();
  const TextRange span =
      node != nullptr
          ? accept.spanOf(*node)
          : TextRange{0, static_cast<TextOffset>(
                             document.textDocument().getText().size())};
  Diagnostic diagnostic{span,
                        DiagnosticSeverity::Error,
                        std::string(context) + ": " + what,
                        {},
                        {}};
  setDataCode(diagnostic, kValidationError);
  accept.accept(std::move(diagnostic));
  services.shared().observabilitySink->publish(
      {.severity = ObservationSeverity::Warning,
       .code = node != nullptr ? ObservationCode::ValidationCheckThrew
                               : ObservationCode::DocumentCheckThrew,
       .message = std::string(node != nullptr ? "a validation check threw: "
                                              : "a document check threw: ") +
                  what,
       .uri = document.uri,
       .languageId = std::string(services.languageMetaData.languageId)});
}

std::size_t DefaultValidationRegistry::hashSlotOf(
    const AstTypeTag* type) const noexcept {
  // Ignore offsets within a tag and mix in the high address bits.
  const auto address = reinterpret_cast<std::uintptr_t>(type);
  return ((address / std::bit_floor(sizeof(AstTypeTag))) ^ (address >> 16)) &
         _typeMask;
}

std::size_t DefaultValidationRegistry::slotOf(
    const AstTypeTag* type) const noexcept {
  std::size_t at = hashSlotOf(type);
  while (_byType[at].type != nullptr && _byType[at].type != type)
    at = (at + 1) & _typeMask;
  return at;
}

std::vector<std::size_t>& DefaultValidationRegistry::entriesOf(
    const AstTypeTag* type) {
  if (type == nullptr) return _everyNode;
  const auto at = slotOf(type);
  if (at != hashSlotOf(type)) _direct = false;
  auto& row = _byType[at];
  if (!row.type) ++_typeCount;
  row.type = type;
  return row.entries;
}

void DefaultValidationRegistry::recordCategory(
    const ValidationCategory* category) {
  if (category == nullptr || category == &kBuiltIn)
    throw ValidationRegistrationError(
        "a validation check needs a category other than null or `kBuiltIn`");
  if (std::ranges::find(_categories, category) == _categories.end())
    _categories.push_back(category);
}

void DefaultValidationRegistry::fileDocumentCheck(
    std::vector<DocumentCheckEntry>& into, DocumentCheck check,
    const ValidationCategory* category) {
  if (!check) return;
  room_for_one(into);
  recordCategory(category);
  into.emplace_back(category, std::move(check));
}

void DefaultValidationRegistry::registerCheck(
    ValidationCheckRegistration registration,
    const ValidationCategory* category) {
  if (!registration.check) return;
  const auto* target = registration.target;
  std::span<const AstTypeTag* const> family(&target, 1);
  if (target != nullptr) {
    const auto types = services.astReflection->getAllSubTypes(target);
    if (types.empty())
      throw ValidationRegistrationError(
          "the check's target type '" + std::string(target->name) +
          "' is not in the workspace reflection. Install the grammar's "
          "reflection before its checks or fix the target");
    if (!registration.exactTypeOnly) family = types;
  }

  const auto resize = [&](std::size_t size) {
    auto old = std::exchange(_byType, std::vector<Row>(size));
    _typeMask = size - 1;
    _typeCount = 0;
    _direct = true;
    for (auto& row : old)
      if (row.type) entriesOf(row.type) = std::move(row.entries);
  };

  // Reserve the entire family before publishing the check.
  room_for_one(_checks);
  const auto count = _typeCount + family.size();
  if (target && 4 * count > _byType.size()) resize(std::bit_ceil(4 * count));
  for (const auto* tag : family) room_for_one(entriesOf(tag));
  // Try a wider mask on collision, then fall back to probing.
  while (!_direct && _byType.size() < 16 * _typeCount)
    resize(2 * _byType.size());
  recordCategory(category);
  const auto index = _checks.size();
  _checks.emplace_back(category, std::move(registration.check));
  for (const auto* tag : family) entriesOf(tag).push_back(index);
}

std::size_t DefaultValidationRegistry::checkCount(
    ValidationCategories categories) const noexcept {
  if (categories.empty()) return _checks.size();
  return static_cast<std::size_t>(
      std::ranges::count_if(_checks, [&](const Entry& entry) {
        return detail::runs_category(categories, entry.category);
      }));
}

void DefaultValidationRegistry::runChecks(
    OwnedNodes nodes, ValidationAcceptor& accept,
    ValidationCategories categories, const CancellationToken& token) const {
  using Indices = std::span<const std::size_t>;
  const auto visit = [&](auto lookup, ValidationCategories selected,
                         Indices every) CURSIV_ALWAYS_INLINE {
    for (const AstNode* node : nodes) {
      throwIfCancelled(token);
      const auto run = [&](Indices indices) CURSIV_ALWAYS_INLINE {
        for (const auto index : indices) {
          const auto& entry = _checks[index];
          if (detail::runs_category(selected, entry.category))
            run_one(*this, entry.check, *node, accept, token);
        }
      };
      if (const auto* row = lookup(node->type)) run(row->entries);
      run(every);
    }
  };
  if (_direct && categories.empty()) {
    const auto find = [&](const AstTypeTag* type) {
      const auto& row = _byType[hashSlotOf(type)];
      return row.type == type ? &row : nullptr;
    };
    if (_everyNode.empty())
      visit(find, {}, {});
    else
      visit(find, {}, _everyNode);
  } else {
    const auto find = [&](const AstTypeTag* type) {
      return _byType.empty() ? nullptr : &_byType[slotOf(type)];
    };
    visit(find, categories, _everyNode);
  }
}

}  // namespace cursiv
