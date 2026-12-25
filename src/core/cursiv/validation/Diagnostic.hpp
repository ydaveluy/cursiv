#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "cursiv/text/TextRange.hpp"
#include "cursiv/utils/JsonValue.hpp"

namespace cursiv {

// The values are LSP's wire values.
enum class DiagnosticSeverity : std::uint8_t {
  Error = 1,
  Warning = 2,
  Information = 3,
  Hint = 4,
};

// UI hints: `Unnecessary` renders greyed out, `Deprecated` struck through.
enum class DiagnosticTag : std::uint8_t { Unnecessary = 1, Deprecated = 2 };

// LSP's `integer | string`, carried as the variant it is, with the two
// comparisons every consumer writes: `*code == "..."` is one expression
// whichever alternative is held.
struct DiagnosticCode {
  std::variant<std::int32_t, std::string> value;

  // The owning spellings convert implicitly; the borrowed ones are explicit, so
  // `*code == "..."` means the comparison below and never a conversion into a
  // second code.
  explicit(false) DiagnosticCode(std::string v) noexcept
      : value(std::move(v)) {}
  explicit DiagnosticCode(std::string_view v) : value(std::string(v)) {}
  explicit DiagnosticCode(const char* v)
      : value(v == nullptr ? std::string() : std::string(v)) {}
  explicit(false) DiagnosticCode(std::int32_t v) noexcept : value(v) {}

  [[nodiscard]] bool isString() const noexcept {
    return std::holds_alternative<std::string>(value);
  }
  [[nodiscard]] bool isInteger() const noexcept {
    return std::holds_alternative<std::int32_t>(value);
  }
  // Precondition on each: the matching alternative is held.
  [[nodiscard]] const std::string& string() const {
    return std::get<std::string>(value);
  }
  [[nodiscard]] std::int32_t integer() const {
    return std::get<std::int32_t>(value);
  }

  [[nodiscard]] bool operator==(std::string_view other) const noexcept {
    return isString() && string() == other;
  }
  [[nodiscard]] bool operator==(std::int32_t other) const noexcept {
    return isInteger() && integer() == other;
  }
  [[nodiscard]] bool operator==(const DiagnosticCode&) const = default;
};

// An additional location a diagnostic points at. An empty `uri` means this same
// document, which is what most checks mean.
struct DiagnosticRelatedInformation {
  std::string uri;
  std::string message;
  TextRange range{};
};

namespace detail {

// One edit offered on a diagnostic: `newText` replaces `range` of the
// diagnosed document, and an empty range inserts.
struct QuickFix {
  std::string title;
  TextRange range{};
  std::string newText;
};

}  // namespace detail

// A plain diagnostic needs no storage for editor details. Copies own
// independent fields, including the JSON payload.
class DiagnosticDetails {
 public:
  struct Fields {
    std::optional<std::string> codeDescription;
    std::vector<DiagnosticTag> tags;
    std::vector<DiagnosticRelatedInformation> relatedInformation;
    std::optional<JsonValue> data;
    // Offered by the code actions, never published with the diagnostic.
    std::vector<detail::QuickFix> quickFixes;
  };

  DiagnosticDetails() = default;
  DiagnosticDetails(DiagnosticDetails&&) noexcept = default;
  DiagnosticDetails(const DiagnosticDetails& other);
  ~DiagnosticDetails();
  DiagnosticDetails& operator=(DiagnosticDetails other) noexcept {
    _fields.swap(other._fields);
    return *this;
  }

  [[nodiscard]] const Fields& read() const noexcept;
  [[nodiscard]] Fields& edit();

 private:
  std::unique_ptr<Fields> _fields;
};

struct Diagnostic {
  TextRange range{};
  DiagnosticSeverity severity = DiagnosticSeverity::Error;
  std::string message;
  std::string_view source;  // the language name, static
  std::optional<DiagnosticCode> code = {};
  DiagnosticDetails details = {};

  [[nodiscard]] const JsonValue* dataField(std::string_view key) const {
    const auto& data = details.read().data;
    return data ? data->field(key) : nullptr;
  }
};

// The internal action identifier is independent of the displayed code.
inline constexpr std::string_view kDataCode = "code";

[[nodiscard]] inline std::string_view dataCode(const Diagnostic& d) {
  const auto* code = d.dataField(kDataCode);
  return code && code->isString() ? std::string_view(code->string())
                                  : std::string_view{};
}

inline void setDataCode(Diagnostic& d, std::string_view code) {
  auto& data = d.details.edit().data;
  if (!data || !data->isObject()) data.emplace(JsonValue::Object{});
  data->object()[kDataCode] = std::string(code);
}

}  // namespace cursiv
