#pragma once

#include <algorithm>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

#include "cursiv/formatting/Formatter.hpp"
#include "cursiv/formatting/FormattingAction.hpp"
#include "cursiv/protocol/Types.hpp"
#include "cursiv/services/CoreServices.hpp"
#include "cursiv/services/DefaultCoreService.hpp"
#include "cursiv/syntax-tree/AstField.hpp"
#include "cursiv/syntax-tree/AstNode.hpp"
#include "cursiv/syntax-tree/CstNode.hpp"
#include "cursiv/syntax-tree/CstUtils.hpp"
#include "cursiv/text/Range.hpp"
#include "cursiv/text/TextEdit.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/workspace/Document.hpp"

// What a language's author writes, and the base that turns it into edits.
// Dispatch uses `node->type`, the exact runtime type.

namespace cursiv {

template <class NodeT>
class NodeFormatter {
  // The AST class that declares the member `Ptr` points to: a rule may name a
  // member of its node's class or of one of its bases.
  template <auto Ptr>
  using property_owner = typename detail::field_tag<Ptr>::owner;

 public:
  NodeFormatter(const Document& document, const AstNode* node,
                detail::FormattingActions& actions) noexcept
      : _document(&document), _node(node), _actions(&actions) {}

  // The record a node was built from -- the construction's own, or any node
  // already in hand.
  [[nodiscard]] FormattingRegion node(const AstNode& node) const {
    return FormattingRegion(node.cstNodeId, _actions);
  }

  [[nodiscard]] FormattingRegion nodes(
      std::span<const AstNode* const> nodes) const {
    std::vector<NodeId> found;
    for (const AstNode* const node : nodes) {
      throwIfCancelled(_actions->cancelToken());
      if (node != nullptr && node->cstNodeId != kNoNode)
        found.push_back(node->cstNodeId);
    }
    return FormattingRegion(std::move(found), _actions);
  }

  // The first record writing `Property` by default. A list index past the
  // end selects the last record.
  template <auto Property>
    requires std::derived_from<NodeT, property_owner<Property>>
  [[nodiscard]] FormattingRegion property(std::size_t index = 0) const {
    if (!searchable()) return {};
    const CstNodeView at = findNodeForProperty(
        *_node, cursiv::detail::member_identifier<Property>(), index, _document,
        _actions->cancelToken());
    if (!at) return {};
    return FormattingRegion(at.id, _actions);
  }

  // Every record that writes any of the given members, member by member in
  // the order given.
  template <auto... Properties>
    requires(sizeof...(Properties) > 0 &&
             (std::derived_from<NodeT, property_owner<Properties>> && ...))
  [[nodiscard]] FormattingRegion properties() const {
    std::vector<NodeId> found;
    if (searchable())
      (appendIds(found,
                 findNodesForProperty(
                     *_node, cursiv::detail::member_identifier<Properties>(),
                     _document, _actions->cancelToken())),
       ...);
    return FormattingRegion(std::move(found), _actions);
  }

  // The `index`-th `keyword` among this construction's visible descendants, not
  // only its children. An index past the end selects nothing.
  [[nodiscard]] FormattingRegion keyword(std::string_view keyword,
                                         std::size_t index = 0) const {
    if (!searchable()) return {};
    // The first one is found without listing the others.
    if (index == 0) {
      const CstNodeView first = findNodeForKeyword(
          *_node, keyword, 0, _document, _actions->cancelToken());
      if (!first) return {};
      return FormattingRegion(first.id, _actions);
    }
    const std::vector<CstNodeView> found = findNodesForKeyword(
        *_node, keyword, _document, _actions->cancelToken());
    if (index >= found.size()) return {};
    return FormattingRegion(found[index].id, _actions);
  }

  template <class... Keywords>
    requires(sizeof...(Keywords) > 0 &&
             (std::convertible_to<Keywords, std::string_view> && ...))
  [[nodiscard]] FormattingRegion keywords(Keywords&&... keywords) const {
    std::vector<NodeId> found;
    if (searchable())
      (appendIds(found,
                 findNodesForKeyword(
                     *_node, std::string_view(std::forward<Keywords>(keywords)),
                     _document, _actions->cancelToken())),
       ...);
    return FormattingRegion(std::move(found), _actions);
  }

  // A rule on a hidden record, such as a comment, sets its margin only.
  [[nodiscard]] FormattingRegion cst(std::span<const NodeId> nodes) const {
    return FormattingRegion(std::vector<NodeId>(nodes.begin(), nodes.end()),
                            _actions);
  }

  // What lies between two single-record regions, such as the braces whose
  // content gets indented. Searched from the node: without one, nothing.
  [[nodiscard]] FormattingRegion interior(const FormattingRegion& open,
                                          const FormattingRegion& close) const {
    if (!searchable() || open.nodes().size() != 1 || close.nodes().size() != 1)
      return {};
    return FormattingRegion(
        interiorNodes(*_node, open.nodes()[0], close.nodes()[0], _document,
                      _actions->cancelToken()),
        _actions);
  }

 private:
  // A node to search from: a builder may be handed none.
  [[nodiscard]] bool searchable() const noexcept { return _node != nullptr; }

  void appendIds(std::vector<NodeId>& out,
                 const std::vector<CstNodeView>& found) const {
    for (const CstNodeView& at : found) {
      throwIfCancelled(_actions->cancelToken());
      out.push_back(at.id);
    }
  }

  // The node's document, given to every search so none walks up to the root.
  const Document* _document;
  const AstNode* _node;
  detail::FormattingActions* _actions;
};

// The one argument a rule method receives besides its node.
class FormattingBuilder {
 public:
  FormattingBuilder(const Document& document,
                    detail::FormattingActions& actions) noexcept
      : _document(&document), _actions(&actions) {}

  [[nodiscard]] const CancellationToken& cancelToken() const noexcept {
    return _actions->cancelToken();
  }

  template <class NodeT>
    requires std::derived_from<std::remove_cv_t<NodeT>, AstNode>
  [[nodiscard]] NodeFormatter<std::remove_cv_t<NodeT>> getNodeFormatter(
      const NodeT* node) const {
    return NodeFormatter<std::remove_cv_t<NodeT>>(*_document, node, *_actions);
  }

 private:
  const Document* _document;
  detail::FormattingActions* _actions;
};

class AbstractFormatter : public Formatter, protected DefaultCoreService {
 public:
  [[nodiscard]] std::vector<TextEdit> formatDocument(
      const Document& document, const lsp::DocumentFormattingParams& params,
      const CancellationToken& token) const override;

  [[nodiscard]] std::vector<TextEdit> formatDocumentRange(
      const Document& document,
      const lsp::DocumentRangeFormattingParams& params,
      const CancellationToken& token) const override;

  [[nodiscard]] std::vector<TextEdit> formatDocumentOnType(
      const Document& document,
      const lsp::DocumentOnTypeFormattingParams& params,
      const CancellationToken& token) const override;

 protected:
  explicit AbstractFormatter(const CoreServices& core) noexcept
      : DefaultCoreService(core) {}

  // Declared as members so a rule reads `oneSpace` and `formatBlock`
  // directly, never namespace-qualified.
  using MultilineCommentFormatOptions = cursiv::MultilineCommentFormatOptions;
  using HiddenNodeFormatter = cursiv::HiddenNodeFormatter;

  // Leaves the gap as written: a language names it to keep a compound shape's
  // default off a boundary.
  static constexpr FormattingAction keep{};
  static constexpr FormattingAction noSpace{
      .move = FormattingMove{.characters = 0}};
  static constexpr FormattingAction oneSpace{
      .move = FormattingMove{.characters = 1}};
  static constexpr FormattingAction newLine{.move = FormattingMove{.lines = 1}};
  // A break and a level at once: the break puts the child on its own line and
  // the level travels down its whole subtree.
  static constexpr FormattingAction indent{
      .move = FormattingMove{.tabs = 1, .lines = 1}};
  static constexpr FormattingAction noIndent{.move = FormattingMove{.tabs = 0}};

  [[nodiscard]] static FormattingAction spaces(
      std::int32_t count, FormattingActionOptions options = {});
  [[nodiscard]] static FormattingAction newLines(
      std::int32_t count, FormattingActionOptions options = {});

  // Several candidate shapes, and the engine keeps the one the author already
  // wrote: `fit(oneSpace, newLine)` leaves a one-line construction on one line
  // and a spread one spread.
  template <std::same_as<FormattingAction>... Actions>
    requires(sizeof...(Actions) > 0)
  [[nodiscard]] static FormattingAction fit(const Actions&... actions) {
    return fitAll({&actions...});
  }

  // An empty block stays on its line; a block with content opens a line
  // after `open` and before `close`, and puts `contentIndent` before the
  // content.
  static void formatBlock(FormattingRegion open, FormattingRegion close,
                          FormattingRegion content = {},
                          const FormattingAction& contentIndent = indent);

  // `a, b, c`: a space after each separator, none before.
  static void formatSeparatedList(FormattingRegion separators);

  // The comment's text with its blanks tidied, for `HiddenNodeFormatter`'s
  // `replace`. A comment of another shape, or with a longer marker such as
  // `/*****`, gives an empty text, which leaves it as written.
  [[nodiscard]] static std::string formatLineComment(
      const HiddenNodeFormatter& comment, std::string_view start = "//");
  // The same for a block comment. Over several lines, each marker is alone on
  // its line, and the text keeps its breaks and its relative indentation.
  [[nodiscard]] static std::string formatMultilineComment(
      const HiddenNodeFormatter& comment,
      const MultilineCommentFormatOptions& options = {});

  // Registers a rule method of this formatter for exactly `NodeT`.
  template <class NodeT, class FormatterT>
    requires std::derived_from<std::remove_cv_t<NodeT>, AstNode> &&
             std::derived_from<std::remove_cv_t<FormatterT>, AbstractFormatter>
  void on(void (FormatterT::*method)(FormattingBuilder&,
                                     const std::remove_cv_t<NodeT>*) const) {
    if (method == nullptr) return;
    using Node = std::remove_cv_t<NodeT>;
    _formatters.insert_or_assign(
        &cursiv::kAstTypeTag<Node>,
        [method](const AbstractFormatter& self, FormattingBuilder& builder,
                 const AstNode* node) {
          (static_cast<const FormatterT&>(self).*method)(builder,
                                                         ast_cast<Node>(node));
        });
  }

  // Registers a rule method for one hidden terminal -- a comment.
  template <class FormatterT>
    requires std::derived_from<std::remove_cv_t<FormatterT>, AbstractFormatter>
  void onHidden(std::string_view terminalRuleName,
                void (FormatterT::*method)(HiddenNodeFormatter&) const) {
    if (terminalRuleName.empty() || method == nullptr) return;
    _hiddenFormatters.insert_or_assign(
        std::string(terminalRuleName),
        [method](const AbstractFormatter& self, HiddenNodeFormatter& hidden) {
          (static_cast<const FormatterT&>(self).*method)(hidden);
        });
  }

  // A range is formattable when every error lies after it: an error after the
  // selection cannot have moved what is inside it.
  [[nodiscard]] bool isFormatRangeErrorFree(
      const Document& document, const Range& range,
      const CancellationToken& token) const;

  // Declares the rules for one AST node. The default dispatches what `on<T>`
  // registered, by exact type; override only for a custom dispatch.
  virtual void format(FormattingBuilder& builder, const AstNode* node) const;

  // ...and for one hidden record, by the terminal rule that produced it.
  virtual void formatHidden(HiddenNodeFormatter& hidden) const;

  [[nodiscard]] std::vector<TextEdit> doDocumentFormat(
      const Document& document, const lsp::FormattingOptions& options,
      const std::optional<Range>& range, const CancellationToken& token) const;

 private:
  [[nodiscard]] static FormattingAction fitAll(
      std::initializer_list<const FormattingAction*> actions);

  using FormatCallback = std::function<void(
      const AbstractFormatter&, FormattingBuilder&, const AstNode*)>;
  using HiddenCallback =
      std::function<void(const AbstractFormatter&, HiddenNodeFormatter&)>;

  std::unordered_map<const AstTypeTag*, FormatCallback> _formatters;
  std::map<std::string, HiddenCallback, std::less<>> _hiddenFormatters;
};

}  // namespace cursiv
