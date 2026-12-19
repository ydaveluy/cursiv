#pragma once

#include <algorithm>
#include <concepts>
#include <cstddef>
#include <exception>
#include <initializer_list>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "cursiv/syntax-tree/AstField.hpp"
#include "cursiv/syntax-tree/AstNode.hpp"
#include "cursiv/syntax-tree/Cst.hpp"
#include "cursiv/syntax-tree/CstNodeView.hpp"
#include "cursiv/utils/FunctionRef.hpp"
#include "cursiv/utils/JsonValue.hpp"
#include "cursiv/validation/Diagnostic.hpp"

// What a check emits and where it goes. The sink and document must outlive
// one validation pass; indexed anchors are cached only for the current node.

namespace cursiv {

struct Document;
class ValidationAcceptor;

// A chain builds one diagnostic. Only the last owner emits it.
template <class Node>
class ValidationDiagnosticBuilder final {
 public:
  template <class Message = std::string_view>
  ValidationDiagnosticBuilder(const ValidationAcceptor& acceptor,
                              const Node* node, TextRange span,
                              DiagnosticSeverity severity, Message&& message,
                              std::string_view code)
      : _acceptor(&acceptor),
        _node(node),
        _diagnostic{
            span, severity, std::string(std::forward<Message>(message)), {}} {
    if (!code.empty()) _diagnostic.code.emplace(code);
  }

  ValidationDiagnosticBuilder(ValidationDiagnosticBuilder&& other) noexcept
      : _acceptor(std::exchange(other._acceptor, nullptr)),
        _node(other._node),
        _diagnostic(std::move(other._diagnostic)) {}
  ValidationDiagnosticBuilder& operator=(
      ValidationDiagnosticBuilder&& other) noexcept {
    if (this != &other) {
      emit();
      _acceptor = std::exchange(other._acceptor, nullptr);
      _node = other._node;
      _diagnostic = std::move(other._diagnostic);
    }
    return *this;
  }

  ~ValidationDiagnosticBuilder() noexcept { emit(); }

  // Absolute document offsets, the pair every diagnostic is published as.
  ValidationDiagnosticBuilder& range(TextRange span) noexcept {
    _diagnostic.range = span;
    return *this;
  }

  template <class Code>
    requires std::constructible_from<DiagnosticCode, Code>
  ValidationDiagnosticBuilder& code(
      Code&& value,
      std::optional<std::string_view> description = std::nullopt) {
    _diagnostic.code.emplace(std::forward<Code>(value));
    if (description || _diagnostic.details.read().codeDescription)
      _diagnostic.details.edit().codeDescription = description;
    return *this;
  }

  ValidationDiagnosticBuilder& tags(std::initializer_list<DiagnosticTag> tags) {
    _diagnostic.details.edit().tags = tags;
    return *this;
  }

  // An empty URI refers to the current document.
  ValidationDiagnosticBuilder& relatedInformation(TextRange span,
                                                  std::string_view message,
                                                  std::string_view uri = {}) {
    _diagnostic.details.edit().relatedInformation.emplace_back(
        std::string(uri), std::string(message), span);
    return *this;
  }
  ValidationDiagnosticBuilder& relatedInformation(const AstNode& node,
                                                  std::string_view message,
                                                  std::string_view uri = {});
  ValidationDiagnosticBuilder& relatedInformation(
      std::span<const DiagnosticRelatedInformation> entries) {
    auto& related = _diagnostic.details.edit().relatedInformation;
    related.insert(related.end(), entries.begin(), entries.end());
    return *this;
  }

  ValidationDiagnosticBuilder& relatedInformation(
      std::initializer_list<DiagnosticRelatedInformation> entries) {
    return relatedInformation(std::span(entries));
  }

  // The machine payload round-tripped into `codeAction`.
  ValidationDiagnosticBuilder& data(JsonValue value) {
    _diagnostic.details.edit().data = std::move(value);
    return *this;
  }

  // Anchors on the `index`-th spelling of `keyword` inside the node. Keeps the
  // current range when the keyword is absent, or when this builder was made
  // over a bare span.
  ValidationDiagnosticBuilder& keyword(std::string_view keyword,
                                       std::size_t index = 0) noexcept;

  // Anchors on the record that wrote this member -- the `index`-th for a list
  // member, source order, clamped to the last. When nothing wrote it, or the
  // provider cannot answer, the current range stays.
  template <auto Member>
    requires std::derived_from<Node, typename detail::field_tag<Member>::owner>
  ValidationDiagnosticBuilder& property(std::size_t index = 0) noexcept {
    anchorOnProperty(detail::field_tag<Member>::name, index);
    return *this;
  }

 private:
  void anchorOnProperty(std::string_view member, std::size_t index) noexcept;
  void emit() noexcept;

  const ValidationAcceptor* _acceptor;
  const Node* _node;
  Diagnostic _diagnostic;
};

class ValidationAcceptor {
 public:
  using Sink = cursiv::FunctionRef<void(Diagnostic&&)>;
  using Batches = std::vector<std::vector<Diagnostic>>;

  // The document and destinations must outlive the acceptor. With a batch
  // destination the sink appends individual findings after the latest batch.
  ValidationAcceptor(Sink sink, const Document& document,
                     std::string_view source,
                     Batches* batches = nullptr) noexcept;

  // Messages may be borrowed or moved into the diagnostic.
  template <std::derived_from<AstNode> Node, class Message = std::string_view>
  ValidationDiagnosticBuilder<Node> diagnostic(
      const Node& node, DiagnosticSeverity severity, Message&& message,
      std::string_view code = {}) const {
    return {
        *this, &node, spanOf(node), severity, std::forward<Message>(message),
        code};
  }

  template <class Message = std::string_view>
  ValidationDiagnosticBuilder<AstNode> diagnostic(
      TextRange span, DiagnosticSeverity severity, Message&& message,
      std::string_view code = {}) const {
    return {*this, nullptr, span, severity, std::forward<Message>(message),
            code};
  }

  template <class Target = TextRange, class Message = std::string_view>
    requires std::constructible_from<std::string, Message&&>
  auto error(const Target& target, Message&& message,
             std::string_view code = {}) const {
    return diagnostic(target, DiagnosticSeverity::Error,
                      std::forward<Message>(message), code);
  }

  template <class Target = TextRange, class Message = std::string_view>
    requires std::constructible_from<std::string, Message&&>
  auto warning(const Target& target, Message&& message,
               std::string_view code = {}) const {
    return diagnostic(target, DiagnosticSeverity::Warning,
                      std::forward<Message>(message), code);
  }

  template <class Target = TextRange, class Message = std::string_view>
    requires std::constructible_from<std::string, Message&&>
  auto information(const Target& target, Message&& message,
                   std::string_view code = {}) const {
    return diagnostic(target, DiagnosticSeverity::Information,
                      std::forward<Message>(message), code);
  }

  template <class Target = TextRange, class Message = std::string_view>
    requires std::constructible_from<std::string, Message&&>
  auto hint(const Target& target, Message&& message,
            std::string_view code = {}) const {
    return diagnostic(target, DiagnosticSeverity::Hint,
                      std::forward<Message>(message), code);
  }

  void accept(Diagnostic&& diagnostic) const;
  // Consumes diagnostics already emitted by worker acceptors, preserving
  // their source and batch order.
  void acceptBatches(Batches batches) const;
  [[nodiscard]] std::string_view source() const noexcept { return _source; }

  // Rethrows the error that lost a diagnostic, if any. Call it after the
  // checks: a builder emits from its destructor, which cannot throw.
  void throwIfDiagnosticLost() const;

  // The document the diagnostics are about.
  [[nodiscard]] const Document& document() const noexcept { return *_document; }

  // The CST span of a node, `{0, 0}` for one no CST node produced.
  [[nodiscard]] TextRange spanOf(const AstNode& node) const noexcept;
  // The span of a name that is a slice of the document (or of its translated
  // text), and the node's own span when it is not: a `string` holds its own.
  [[nodiscard]] TextRange spanOfName(std::string_view borrowed,
                                     const AstNode& node) const noexcept;

  // The CST anchors behind `.property`/`.keyword`. `nullopt` means "no better
  // anchor": the caller keeps what it has.
  [[nodiscard]] std::optional<TextRange> propertySpan(
      const AstNode& node, std::string_view member,
      std::size_t index) const noexcept;
  [[nodiscard]] std::optional<TextRange> keywordSpan(
      const AstNode& node, std::string_view keyword,
      std::size_t index) const noexcept;

 private:
  struct Anchor {
    std::string name;
    bool keyword;
    std::vector<CstNodeView> nodes;
  };

  std::optional<TextRange> anchorSpan(const AstNode& node,
                                      std::string_view name, std::size_t index,
                                      bool keyword) const noexcept;
  // The document a node was read into, null where it was read into none.
  const Document* documentOf(const AstNode& node) const noexcept;

  Sink _sink;
  const Document* _document;
  const Cst* _cst = nullptr;
  std::string_view _text;
  std::string_view _source;
  // Distinct AST nodes can share a CST record.
  mutable const AstNode* _anchorNode = nullptr;
  mutable std::vector<Anchor> _anchors;
  // The first error that lost a diagnostic.
  mutable std::exception_ptr _lost;

  // The default collector adopts completed runs in emission order.
  Batches* _runs;
};

// Builder bodies that need the acceptor's surface.

template <class Node>
inline ValidationDiagnosticBuilder<Node>&
ValidationDiagnosticBuilder<Node>::relatedInformation(const AstNode& node,
                                                      std::string_view message,
                                                      std::string_view uri) {
  return relatedInformation(
      _acceptor == nullptr ? TextRange{} : _acceptor->spanOf(node), message,
      uri);
}

template <class Node>
inline ValidationDiagnosticBuilder<Node>&
ValidationDiagnosticBuilder<Node>::keyword(std::string_view keyword,
                                           std::size_t index) noexcept {
  if (_acceptor != nullptr && _node != nullptr)
    if (const std::optional<TextRange> found =
            _acceptor->keywordSpan(*_node, keyword, index);
        found.has_value())
      _diagnostic.range = *found;
  return *this;
}

template <class Node>
inline void ValidationDiagnosticBuilder<Node>::emit() noexcept {
  if (!_acceptor) return;
  _diagnostic.range.end =
      std::max(_diagnostic.range.begin, _diagnostic.range.end);
  try {
    _acceptor->accept(std::move(_diagnostic));
  } catch (...) {
    // The acceptor rethrows the loss after all checks.
  }
}

template <class Node>
inline void ValidationDiagnosticBuilder<Node>::anchorOnProperty(
    std::string_view member, std::size_t index) noexcept {
  if (_acceptor != nullptr && _node != nullptr)
    if (const std::optional<TextRange> found =
            _acceptor->propertySpan(*_node, member, index);
        found.has_value())
      _diagnostic.range = *found;
}

}  // namespace cursiv
