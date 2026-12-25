#pragma once

#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <string_view>

#include "cursiv/syntax-tree/AstField.hpp"
#include "cursiv/syntax-tree/AstNode.hpp"

// One reference site, as plain data a content assist can fill by hand: a
// caret in a container, asking what may be written there.

namespace cursiv {

// The accepted types in declaration order. A narrowing keeps its original
// branch number. An empty filter places no restriction on a scope query.
struct ReferenceFilter {
  std::span<const AstTypeTag* const> types{};
  std::uint8_t first = 0;

  [[nodiscard]] constexpr std::uint8_t branch(
      const AstTypeTag* type) const noexcept {
    if (type != nullptr) {
      auto index = first;
      for (const auto* target : types) {
        if (type->derivesFrom(target)) return index;
        ++index;
      }
    }
    return detail::kNoBranch;
  }

  [[nodiscard]] bool accepts(const AstTypeTag* type) const noexcept {
    return types.empty() || branch(type) != detail::kNoBranch;
  }
};

// One description per declaration, shared by every class that inherits it.
struct PropertyMetaData {
  std::string_view name;
  detail::FieldContent content = detail::FieldContent::value;
  detail::FieldStorage storage = detail::FieldStorage::direct;
  const AstTypeTag* owner = nullptr;
  std::span<const AstTypeTag* const> targets{};

  [[nodiscard]] bool isReference() const noexcept {
    return detail::is_ref_content(content);
  }
};

struct AstReflection;
struct Document;
struct NextFeature;

struct ReferenceInfo {
  const AstNode* container = nullptr;
  // Set for a linked site. At the caret, getDocument() also checks the
  // container.
  const Document* document = nullptr;
  // What the site spells -- what the linker resolves. Distinct from the name
  // a scope query looks up, which a completion varies over one site.
  std::string_view referenceText;
  const PropertyMetaData* property = nullptr;
  // A site may restrict its property's targets to one class.
  const ReferenceFilter* narrow = nullptr;
  std::optional<std::uint32_t> index;

  [[nodiscard]] const Document* getDocument() const noexcept {
    if (document) return document;
    return container ? container->getDocument() : nullptr;
  }

  [[nodiscard]] std::string_view propertyName() const noexcept {
    return property != nullptr ? property->name : std::string_view{};
  }

  [[nodiscard]] ReferenceFilter filter() const noexcept {
    if (narrow != nullptr) return *narrow;
    return property != nullptr ? ReferenceFilter{property->targets}
                               : ReferenceFilter{};
  }

  // What the lookup of a failed site threw, for its diagnostic. Empty
  // otherwise.
  std::string_view failure = {};
  // The place of a linked site among its document's references.
  std::uint32_t rank = std::numeric_limits<std::uint32_t>::max();
};

namespace detail {

// The cross-reference `next` fills with `container` at the caret, the root
// where no node stands there, as a completion asks the scope. A node made for
// the occasion is owned by `entered`, and the answer holds as long as it does.
[[nodiscard]] std::optional<ReferenceInfo> reference_at_caret(
    const AstReflection& reflection, const Document& document,
    AstNode* container, const NextFeature& next, AstNodePtr& entered);

}  // namespace detail

}  // namespace cursiv
