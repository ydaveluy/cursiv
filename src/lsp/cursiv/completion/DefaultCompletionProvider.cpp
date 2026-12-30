#include "cursiv/completion/DefaultCompletionProvider.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

#include "cursiv/completion/FuzzyMatcher.hpp"
#include "cursiv/documentation/DocumentationProvider.hpp"
#include "cursiv/grammar/Grammar.hpp"
#include "cursiv/grammar/NextFeature.hpp"
#include "cursiv/parser/Parser.hpp"
#include "cursiv/protocol/Types.hpp"
#include "cursiv/references/NameProvider.hpp"
#include "cursiv/references/ScopeProvider.hpp"
#include "cursiv/runtime/LanguageServer.hpp"
#include "cursiv/services/SharedLspServices.hpp"
#include "cursiv/symbols/NodeKindProvider.hpp"
#include "cursiv/syntax-tree/AstNode.hpp"
#include "cursiv/syntax-tree/AstReflection.hpp"
#include "cursiv/syntax-tree/Cst.hpp"
#include "cursiv/syntax-tree/CstLeaf.hpp"
#include "cursiv/syntax-tree/CstNode.hpp"
#include "cursiv/syntax-tree/CstUtils.hpp"
#include "cursiv/syntax-tree/ReferenceInfo.hpp"
#include "cursiv/text/Position.hpp"
#include "cursiv/text/TextEdit.hpp"
#include "cursiv/text/scalar_at.hpp"
#include "cursiv/text/unicode/UnicodeRanges.hpp"
#include "cursiv/text/word_scalar.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/utils/FunctionRef.hpp"
#include "cursiv/utils/Nearest.hpp"
#include "cursiv/workspace/AstNodeDescription.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/DocumentId.hpp"
#include "cursiv/workspace/TextDocument.hpp"

namespace cursiv {

namespace {

// The owner of the leaf holding `offset`, else of the last one before it: null
// where neither stands. Trivia and what a repair discarded hold nothing.
[[nodiscard]] AstNode* node_at(const Cst& cst, TextOffset offset) {
  if (const CstLeaf at = findLeafAtOffset(cst, offset);
      at && !at.hidden && !at.recovered)
    return ownerOfLeaf(cst, at.id);
  return ownerAt(cst, offset);
}

[[nodiscard]] bool is_letter(char32_t scalar) noexcept {
  return unicode::within(unicode::kL, std::size(unicode::kL), scalar);
}

// Where the first character that `is` accepts starts, or the end of `text`.
[[nodiscard]] std::size_t find_scalar(std::string_view text,
                                      bool (*is)(char32_t)) {
  std::size_t at = 0;
  for (std::size_t len = 0; at < text.size();
       at += std::max<std::size_t>(len, 1))
    if (is(scalarAt(text.data() + at, text.size() - at, len))) break;
  return at;
}

// An answer is full at this many items. A reference still offers this many
// names, the nearest to what is typed, and keywords always come. `isIncomplete`
// is always true, so what the author types next asks again.
constexpr std::size_t kMaxItems = 1000;

// Kind, label and detail: two homonyms of different types stay apart. Read
// through views: the items outlive the set, and nothing is copied per item.
struct ItemKey {
  unsigned kind;
  std::string_view label;
  std::string_view detail;
  bool operator==(const ItemKey&) const = default;
};
struct ItemKeyHash {
  std::size_t operator()(const ItemKey& key) const noexcept {
    return std::hash<std::string_view>{}(key.label) ^
           std::hash<std::string_view>{}(key.detail);
  }
};

// Whether `record` only reads tokens outside `[from, to)`, as a data rule does:
// no member and no node of its own. `[from, to)` is an inner rule's.
[[nodiscard]] bool writes_nothing(const Cst& cst, const Grammar& grammar,
                                  NodeId record, NodeId from, NodeId to) {
  const auto writes = [&](NodeId k) {
    const CstNode& n = cst[k];
    return !n.isHidden() &&
           (!grammar.recordProperty(n).empty() ||
            (n.subtreeSize > 1 && grammar.recordRule(n).empty()));
  };
  for (NodeId k = cst.subtreeBegin(record); k < from; ++k)
    if (writes(k)) return false;
  for (NodeId k = to; k < record; ++k)
    if (writes(k)) return false;
  return true;
}

}  // namespace

AstNode* CompletionContext::node() const {
  if (!_node.has_value())
    _node = node_at(document.parseResult.cst(), _nodeOffset);
  return *_node;
}

lsp::CompletionList DefaultCompletionProvider::getCompletion(
    const Document& document, const lsp::CompletionParams& params,
    const CancellationToken& cancelToken) const {
  throwIfCancelled(cancelToken);
  lsp::CompletionList list;
  list.isIncomplete = true;
  std::vector<lsp::CompletionItem> items;
  const auto accept = [&](const CompletionContext& context,
                          CompletionValueItem&& value) {
    if (fillCompletionItem(context, value))
      items.push_back(std::move(static_cast<lsp::CompletionItem&>(value)));
    return items.size() < kMaxItems;
  };
  buildContexts(document, params, cancelToken,
                [&](const CompletionContext& context) {
                  for (const NextFeature& next : context.features) {
                    throwIfCancelled(cancelToken);
                    completionFor(context, next, accept);
                  }
                  return continueCompletion(items);
                });
  list.items = deduplicateItems(std::move(items));
  return list;
}

void DefaultCompletionProvider::buildContexts(
    const Document& document, const lsp::CompletionParams& params,
    const CancellationToken& cancelToken,
    FunctionRef<bool(const CompletionContext&)> visit) const {
  const Position position = params.position;
  const TextDocument& lines = document.textDocument();
  const std::string_view text = lines.getText();
  const TextOffset offset = std::min(lines.offsetAt(position, cancelToken),
                                     static_cast<TextOffset>(text.size()));
  const Cst& cst = document.parseResult.cst();
  if (detail::in_comment(cst, offset)) return;
  const std::uint32_t line = lines.positionAt(offset, cancelToken).line;
  const TextOffset lineStart = lines.offsetAt({line, 0}, cancelToken);
  const TextOffset lineEnd = lines.offsetAt(
      {line, std::numeric_limits<std::uint32_t>::max()}, cancelToken);
  // The data rule already asked: a rule of one token is not asked again as that
  // token.
  std::optional<std::pair<TextOffset, TextOffset>> asked;
  // One token, `identifier` its part on the caret's line where it spans lines.
  const auto ask = [&](TextOffset begin, TextOffset end, TextOffset nodeOffset,
                       std::string_view identifier) {
    if (asked == std::pair{begin, end}) return true;
    // An item is asked in the place of the text it would touch, up to the next
    // gap: a keyword glued to a word reads as another word.
    TextOffset resume = end;
    for (NodeId r = cst.leafAfter(end); r < cst.size(); r = cst.nextLeaf(r)) {
      const CstLeaf leaf = cst.asLeaf(r);
      if (leaf.hidden || leaf.begin > resume) break;
      resume = std::max(resume, leaf.end);
    }
    std::vector<NextFeature> features;
    findFeaturesAt(document, begin, resume, features, cancelToken);
    const TextOffset from = std::max(begin, lineStart);
    const CompletionContext context(
        document, features, begin, end, nodeOffset, offset, position,
        identifier, lines.rangeAt(from, offset, cancelToken),
        lines.rangeAt(from, std::min(end, lineEnd), cancelToken),
        params.context, cancelToken);
    return visit(context);
  };
  // What is typed is matched as the parser read it.
  const auto typed_from = [&](TextOffset begin) {
    return detail::read_text(cst, std::max(begin, lineStart), offset);
  };

  // All a data rule holds up to the caret is what is typed of it, so a comment
  // inside it matches nothing.
  const auto rule = findDataTypeRuleStart(cst, offset);
  if (rule.has_value() && !ask(rule->first, rule->second, rule->first,
                               detail::read_text(cst, rule->first, offset)))
    return;
  asked = rule;

  const CompletionBacktrackingInformation tokens =
      backtrackToAnyToken(cst, offset);
  // A caret still before the next token stands on the previous one's node.
  const TextOffset nodeOffset =
      offset <= tokens.nextTokenStart && tokens.previousTokenStart.has_value()
          ? *tokens.previousTokenStart
          : tokens.nextTokenStart;
  bool performNext = true;
  if (tokens.previousTokenEnd == offset) {
    const TextOffset start = *tokens.previousTokenStart;
    const std::string_view token = detail::read_text(cst, start, offset);
    // What may replace the token is asked only where it spells a word.
    if (find_scalar(token, detail::word_scalar) != token.size() &&
        !ask(start, offset, nodeOffset, typed_from(start)))
      return;
    performNext = performNextTokenCompletion(document, token, start, offset);
    if (performNext && !ask(offset, offset, nodeOffset, {})) return;
    // When no token holds the caret, the next token is the place just asked.
    if (tokens.nextTokenStart == offset && tokens.nextTokenEnd == offset)
      return;
  }
  if (performNext || node_at(cst, nodeOffset) == nullptr)
    (void)ask(tokens.nextTokenStart, tokens.nextTokenEnd, nodeOffset,
              typed_from(tokens.nextTokenStart));
}

void DefaultCompletionProvider::findFeaturesAt(
    const Document& document, TextOffset offset, TextOffset end,
    std::vector<NextFeature>& features,
    const CancellationToken& cancelToken) const {
  services.parser->nextFeaturesAt(document.parseResult.cst(), offset, end,
                                  features, cancelToken);
}

bool DefaultCompletionProvider::performNextTokenCompletion(
    const Document&, std::string_view text, TextOffset, TextOffset) const {
  return !text.empty() && !is_letter(detail::last_scalar(text));
}

std::optional<std::pair<TextOffset, TextOffset>>
DefaultCompletionProvider::findDataTypeRuleStart(const Cst& cst,
                                                 TextOffset offset) const {
  const Grammar& grammar = services.parser->getGrammar();
  const CstLeaf leaf = detail::leaf_at_caret(cst, offset);
  if (!leaf || leaf.hidden) return std::nullopt;
  // A data rule of one token has no record but its leaf.
  NodeId found = grammar.recordIsDataRule(cst[leaf.id]) ? leaf.id : kNoNode;
  NodeId from = leaf.id;
  NodeId to = leaf.id;
  for (NodeId i = leaf.id + 1; i < cst.size(); ++i) {
    if (!cst.contains(i, leaf.id)) continue;
    if (grammar.recordRule(cst[i]).empty() ||
        !writes_nothing(cst, grammar, i, from, to))
      break;
    found = i;
    from = cst.subtreeBegin(i);
    to = i;
  }
  if (found == kNoNode) return std::nullopt;
  return std::pair{cst[found].begin, cst[found].end};
}

CompletionBacktrackingInformation
DefaultCompletionProvider::backtrackToAnyToken(const Cst& cst,
                                               TextOffset offset) const {
  const auto is_token = [](const CstLeaf& leaf) {
    return !leaf.hidden && leaf.end > leaf.begin;
  };
  CompletionBacktrackingInformation out;
  out.nextTokenStart = out.nextTokenEnd = offset;
  const NodeId first = cst.leafAfter(offset);
  for (NodeId r = first; r > 0;)
    if (const CstLeaf before = cst.asLeaf(r = cst.leafBefore(r));
        is_token(before)) {
      out.previousTokenStart = before.begin;
      out.previousTokenEnd = before.end;
      break;
    }
  for (NodeId r = first; r < cst.size(); r = cst.nextLeaf(r))
    if (const CstLeaf after = cst.asLeaf(r); is_token(after)) {
      if (after.begin < offset) {
        out.nextTokenStart = after.begin;
        out.nextTokenEnd = after.end;
      }
      break;
    }
  return out;
}

bool DefaultCompletionProvider::continueCompletion(
    const std::vector<lsp::CompletionItem>& items) const {
  return items.empty();
}

std::vector<lsp::CompletionItem> DefaultCompletionProvider::deduplicateItems(
    std::vector<lsp::CompletionItem> items) const {
  std::unordered_set<ItemKey, ItemKeyHash> seen;
  seen.reserve(items.size());
  std::vector<bool> doubled(items.size());
  std::size_t doubles = 0;
  for (std::size_t i = 0; i < items.size(); ++i) {
    const lsp::CompletionItem& item = items[i];
    const std::string_view detail = item.detail.has_value()
                                        ? std::string_view(*item.detail)
                                        : std::string_view{};
    const unsigned kind =
        item.kind.has_value() ? static_cast<unsigned>(*item.kind) : ~0u;
    doubled[i] = !seen.emplace(kind, item.label, detail).second;
    if (doubled[i]) ++doubles;
  }
  if (doubles == 0) return items;
  // The keys read the items' strings: the items move once all are told.
  std::vector<lsp::CompletionItem> kept;
  kept.reserve(items.size() - doubles);
  for (std::size_t i = 0; i < items.size(); ++i)
    if (!doubled[i]) kept.push_back(std::move(items[i]));
  return kept;
}

void DefaultCompletionProvider::completionFor(const CompletionContext& context,
                                              const NextFeature& next,
                                              CompletionAcceptor accept) const {
  // A cross-reference is not a token to name but a scope to offer: the grammar
  // names the member, the node at the caret names its class, and reflection
  // joins the two into the reference the scope answers for.
  AstNodePtr entered;
  if (const std::optional<ReferenceInfo> reference =
          detail::reference_at_caret(*services.astReflection, context.document,
                                     context.node(), next, entered)) {
    completionForCrossReference(context, next, *reference, accept);
    return;
  }
  // Everything else is a keyword or nothing at all: a named terminal says
  // nothing of its contents, and a data rule offers its words through its
  // keywords.
  const Grammar& grammar = services.parser->getGrammar();
  if (!grammar.terminalName(next.feature).empty()) return;
  for (const std::string_view spelled : grammar.terminalSpellings(next.feature))
    completionForKeyword(context, next, spelled, accept);
}

void DefaultCompletionProvider::completionForCrossReference(
    const CompletionContext& context, const NextFeature&,
    const ReferenceInfo& reference, CompletionAcceptor accept) const {
  // A candidate kept past its visit, with its name. A declaration the scope
  // gives twice, as a root export does, is one; two of one name are two.
  struct Candidate {
    std::string name;
    AstNodeDescription entry;

    explicit Candidate(const AstNodeDescription& visited)
        : name(visited.name), entry(visited) {
      entry.name = name;
    }
    Candidate(const Candidate&) = delete;
    Candidate& operator=(const Candidate&) = delete;
    bool operator==(const Candidate& other) const {
      return name == other.name && entry.type == other.entry.type &&
             entry.documentId == other.entry.documentId &&
             entry.symbolId == other.entry.symbolId;
    }
  };
  const auto hash = [](const Candidate& candidate) {
    const AstNodeDescription& entry = candidate.entry;
    return std::hash<std::string_view>{}(entry.name) ^
           std::hash<const AstTypeTag*>{}(entry.type) ^
           std::hash<std::uint64_t>{}(
               (std::uint64_t{static_cast<std::uint32_t>(entry.documentId)}
                << 32) ^
               entry.symbolId);
  };
  std::unordered_set<Candidate, decltype(hash)> candidates(16, hash);
  detail::Nearest<const Candidate*> nearest(kMaxItems);
  visitReferenceCandidates(
      reference, context, [&](const AstNodeDescription& visited) {
        throwIfCancelled(context.cancelToken);
        const std::optional<std::uint64_t> distance =
            services.lspShared.fuzzyMatcher->match(context.identifier,
                                                   visited.name);
        if (!distance.has_value() || !nearest.wants(*distance)) return true;
        if (const auto [kept, added] = candidates.emplace(visited); added)
          if (const auto replaced = nearest.add(*distance, &*kept))
            candidates.erase(candidates.find(**replaced));
        return nearest.wants(0);
      });
  for (const Candidate* const candidate : nearest.take()) {
    CompletionValueItem item =
        createReferenceCompletionItem(candidate->entry, reference, context);
    item.matched = item.label.empty();
    (void)accept(context, std::move(item));
  }
}

void DefaultCompletionProvider::visitReferenceCandidates(
    const ReferenceInfo& reference, const CompletionContext&,
    FunctionRef<bool(const AstNodeDescription&)> visitor) const {
  (void)services.scopeProvider->visitScopeEntries(reference, visitor);
}

CompletionValueItem DefaultCompletionProvider::createReferenceCompletionItem(
    const AstNodeDescription& candidate, const ReferenceInfo&,
    const CompletionContext& context) const {
  CompletionValueItem item;
  item.nodeDescription = &candidate;
  item.kind = candidate.node == nullptr
                  ? lsp::CompletionItemKind::Reference
                  : services.lspShared.nodeKindProvider->getCompletionItemKind(
                        *candidate.node);
  if (candidate.type != nullptr)
    item.detail = std::string(candidate.type->name);
  item.sortText = std::string("0");
  if (std::optional<lsp::MarkupContent> documentation =
          getReferenceDocumentation(candidate, context.cancelToken))
    item.documentation = std::move(*documentation);
  return item;
}

// The candidate's own documentation, asked of its language's provider -- a
// global candidate may come from another grammar.
std::optional<lsp::MarkupContent>
DefaultCompletionProvider::getReferenceDocumentation(
    const AstNodeDescription& candidate, const CancellationToken& token) const {
  if (candidate.node == nullptr) return std::nullopt;
  const Document* const candidateDocument = candidate.node->getDocument();
  if (candidateDocument == nullptr) return std::nullopt;
  std::optional<std::string> doc =
      candidateDocument->language->documentationProvider->getDocumentation(
          *candidate.node, candidateDocument, token);
  if (!doc.has_value()) return std::nullopt;
  lsp::MarkupContent content;
  content.kind = lsp::MarkupKind::Markdown;
  content.value = std::move(*doc);
  return content;
}

void DefaultCompletionProvider::completionForKeyword(
    const CompletionContext& context, const NextFeature& next,
    std::string_view keyword, CompletionAcceptor accept) const {
  if (!filterKeyword(context, keyword)) return;
  CompletionValueItem item;
  item.label = std::string(keyword);
  // The symbol that opens the keyword may be typed already, in a token of its
  // own: only the rest is written.
  const std::string_view before =
      context.textDocument.getText().substr(0, context.tokenOffset);
  std::size_t typed = find_scalar(keyword, detail::word_scalar);
  while (typed != 0 && !(before.ends_with(keyword.substr(0, typed)) &&
                         findLeafAtOffset(context.document.parseResult.cst(),
                                          context.tokenOffset - typed)
                                 .begin == context.tokenOffset - typed))
    --typed;
  if (typed != 0 && typed != keyword.size())
    item.insertText = item.filterText = std::string(keyword.substr(typed));
  item.kind = getKeywordCompletionItemKind(keyword);
  item.detail = std::string("Keyword");
  // After the names, which sort `0`.
  item.sortText = std::string("1");
  // The prose the grammar carries over the token, which is the same sentence
  // the hover shows over the same word. A word with several has none here:
  // nothing has read this use yet.
  if (const std::string_view doc =
          services.parser->getGrammar().terminalDoc(next.feature);
      !doc.empty()) {
    lsp::MarkupContent content;
    content.kind = lsp::MarkupKind::Markdown;
    content.value = std::string(doc);
    item.documentation = std::move(content);
  }
  (void)accept(context, std::move(item));
}

lsp::CompletionItemKind DefaultCompletionProvider::getKeywordCompletionItemKind(
    std::string_view) const {
  return lsp::CompletionItemKind::Keyword;
}

bool DefaultCompletionProvider::filterKeyword(const CompletionContext&,
                                              std::string_view keyword) const {
  return find_scalar(keyword, is_letter) != keyword.size();
}

bool DefaultCompletionProvider::fillCompletionItem(
    const CompletionContext& context, CompletionValueItem& value) const {
  if (value.label.empty()) {
    if (value.node != nullptr) {
      const std::optional<std::string_view> name =
          services.nameProvider->getName(*value.node);
      if (!name.has_value()) return false;
      value.label = std::string(*name);
    } else if (value.nodeDescription != nullptr) {
      value.label = std::string(value.nodeDescription->name);
    } else {
      return false;
    }
  }
  if (!value.textEdit.has_value()) {
    if (!value.matched && !services.lspShared.fuzzyMatcher->match(
                              context.identifier, value.label))
      return false;
    value.textEdit = buildCompletionTextEdit(
        context,
        value.insertText.has_value() ? *value.insertText : value.label);
  }
  return true;
}

std::variant<TextEdit, lsp::InsertReplaceEdit>
DefaultCompletionProvider::buildCompletionTextEdit(
    const CompletionContext& context, std::string newText) const {
  if (clientCapabilities.has_value() &&
      clientCapabilities->completionItem.has_value() &&
      clientCapabilities->completionItem->insertReplaceSupport.value_or(
          false)) {
    lsp::InsertReplaceEdit edit;
    edit.newText = std::move(newText);
    edit.insert = context.insertRange;
    edit.replace = context.replaceRange;
    return edit;
  }
  return TextEdit{.range = context.insertRange, .newText = std::move(newText)};
}

DefaultCompletionProvider::DefaultCompletionProvider(
    const LspServices& services)
    : services(services) {
  if (LanguageServer* const server = services.lspShared.languageServer.get())
    server->onInitialize(
        [self = std::weak_ptr(_self)](const lsp::InitializeParams& params) {
          if (const auto alive = self.lock()) (*alive)->initialize(params);
        });
}

void DefaultCompletionProvider::initialize(
    const lsp::InitializeParams& params) {
  clientCapabilities = params.capabilities.textDocument.has_value()
                           ? params.capabilities.textDocument->completion
                           : std::nullopt;
}

}  // namespace cursiv
