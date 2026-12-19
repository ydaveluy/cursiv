#include "cursiv/references/DefaultLinker.hpp"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

#include "cursiv/execution/TaskScheduler.hpp"
#include "cursiv/observability/ObservabilitySink.hpp"
#include "cursiv/references/ScopeProvider.hpp"
#include "cursiv/services/SharedCoreServices.hpp"
#include "cursiv/syntax-tree/AstNode.hpp"
#include "cursiv/syntax-tree/DocumentReferences.hpp"
#include "cursiv/syntax-tree/ReferenceInfo.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/workspace/AstNodeDescription.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/DocumentState.hpp"

namespace cursiv {

namespace {

// What makes two candidates the same answer to a plural lookup.
struct CandidateKey {
  std::uint64_t symbol;  // (document, symbol)
  const AstNode* node;
  bool operator==(const CandidateKey&) const = default;
};
struct CandidateKeyHash {
  std::size_t operator()(const CandidateKey& key) const noexcept {
    return std::hash<std::uint64_t>{}(key.symbol) ^
           std::hash<const AstNode*>{}(key.node);
  }
};

// A narrowed site names just its own type. An ordinary union keeps its order.
std::string not_found_message(const ReferenceInfo& site) {
  const auto types = site.filter().types;
  std::string message;
  message.reserve(72 + site.referenceText.size());
  message.append("Could not resolve reference to ");
  if (types.empty()) message.push_back('?');
  for (std::size_t i = 0; i < types.size(); ++i) {
    if (i) message.append(" or ");
    message.append(types[i]->name);
  }
  message.append(" named '").append(site.referenceText).append("'.");
  return message;
}

// A lookup that failed before its document reached `ComputedScopes`, as a
// direct `link` call can, is a warning to the sink.
void say_if_early(const ReferenceInfo& reference, ObservabilitySink& sink) {
  const Document* const document = reference.getDocument();
  if (document != nullptr && document->state.load(std::memory_order_relaxed) <
                                 DocumentState::ComputedScopes)
    sink.publish({.severity = ObservationSeverity::Warning,
                  .code = ObservationCode::ScopeReadBeforeComputed,
                  .message = "reference resolution before scopes were computed",
                  .uri = document->uri,
                  .languageId = {}});
}

}  // namespace

LinkingError DefaultLinker::createLinkingError(
    const ReferenceInfo& reference, LinkingErrorKind why,
    const AstNodeDescription* targetDescription) const {
  const auto message = [&]() -> std::string {
    using enum LinkingErrorKind;
    switch (why) {
      case Cycle:
        return "Cyclic reference resolution detected for '" +
               std::string(reference.referenceText) + "'.";
      case Thrown:
        if (reference.failure.empty())
          return "An error occurred while resolving reference to '" +
                 std::string(reference.referenceText) + "'.";
        return "An error occurred while resolving reference to '" +
               std::string(reference.referenceText) +
               "': " + std::string(reference.failure);
      case NotFound:
        break;
    }
    return not_found_message(reference);
  };
  return {message(), reference, targetDescription};
}

void DefaultLinker::link(Document& document,
                         const CancellationToken& cancelToken) const {
  DocumentReferences* const table = document.parseResult.references.get();
  if (table == nullptr) return;  // no tree, no work list, nothing to link
  DocumentReferences& references = *table;
  // The builder sets these before linking starts, and they must not be written
  // while another document may resolve through this one; a direct call sets
  // them here.
  if (references.linker != this) references.linker = this;
  if (references.document != &document) references.document = &document;
  auto& scheduler = *shared.taskScheduler;
  scheduler.parallelFor(cancelToken, std::span(references.handles),
                        detail::kReferenceRun,
                        [&](std::span<const detail::RefHandle> run) {
                          references.force(run, cancelToken);
                        });
}

// A document with no tree has nothing to drop, and is reached: a reset to
// `Changed` drops the parse before the unlink.
void DefaultLinker::unlink(Document& document) const {
  DocumentReferences* const table = document.parseResult.references.get();
  if (table == nullptr) return;
  DocumentReferences& references = *table;
  references.reset();
  references.importedNames.clear();
}

const AstNodeDescription* DefaultLinker::getCandidate(
    const ReferenceInfo& reference) const {
  const AstNodeDescription* const found =
      reference.referenceText.empty() ? nullptr
                                      : services.scopeProvider->getScopeEntry(
                                            reference, reference.referenceText);
  if (found == nullptr) say_if_early(reference, *shared.observabilitySink);
  return found;
}

std::vector<const AstNodeDescription*> DefaultLinker::getCandidates(
    const ReferenceInfo& reference) const {
  // Every visible entry of that name the member can hold, in declaration
  // order. The scope provider decides what matches the name: it owns the case
  // policy.
  std::vector<const AstNodeDescription*> candidates;
  // One answer per declaration, keyed by (document, symbol) and node: an outer
  // scope repeats what an inner one gave. A few are compared in place, then a
  // set keeps many homonyms linear.
  constexpr std::size_t kCompared = 16;
  const auto key = [](const AstNodeDescription& entry) {
    return CandidateKey{
        (static_cast<std::uint64_t>(entry.documentId) << 32) | entry.symbolId,
        entry.node};
  };
  std::unordered_set<CandidateKey, CandidateKeyHash> seen;
  const auto fresh = [&](const AstNodeDescription& entry) {
    if (candidates.size() < kCompared)
      return std::ranges::none_of(candidates, [&](const auto* held) {
        return key(*held) == key(entry);
      });
    if (seen.empty())
      for (const auto* held : candidates) seen.insert(key(*held));
    return seen.insert(key(entry)).second;
  };
  if (!reference.referenceText.empty())
    (void)services.scopeProvider->visitScopeEntries(
        reference, reference.referenceText,
        [&](const AstNodeDescription& entry) {
          if (fresh(entry)) candidates.push_back(&entry);
          return true;
        });
  if (candidates.empty()) say_if_early(reference, *shared.observabilitySink);
  return candidates;
}

}  // namespace cursiv
