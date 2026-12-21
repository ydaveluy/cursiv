#include "cursiv/syntax-tree/DefaultDocumentReferences.hpp"

#include <algorithm>
#include <atomic>
#include <bit>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "cursiv/observability/ObservabilitySink.hpp"
#include "cursiv/references/Linker.hpp"
#include "cursiv/services/CoreServices.hpp"
#include "cursiv/services/SharedCoreServices.hpp"
#include "cursiv/syntax-tree/AstNode.hpp"
#include "cursiv/syntax-tree/Cst.hpp"
#include "cursiv/syntax-tree/ReferenceInfo.hpp"
#include "cursiv/syntax-tree/SourceTranslation.hpp"
#include "cursiv/text/TextOffset.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/utils/LazyIndex.hpp"
#include "cursiv/utils/macros.hpp"
#include "cursiv/workspace/AstNodeDescription.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/DocumentState.hpp"

namespace cursiv {

namespace {

// A reference's span at the document's offsets: a translation moves it as it
// moved the tree.
TextRange in_document(const Cst& cst, TextRange span) noexcept {
  const SourceTranslation* const translation = cst.translation();
  return translation != nullptr ? translation->original(span) : span;
}

// What a provider threw, said in words.
std::string what_of(const std::exception_ptr& failure) noexcept {
  try {
    try {
      std::rethrow_exception(failure);
    } catch (const std::exception& thrown) {
      return thrown.what();
    } catch (...) {  // NOLINT(bugprone-empty-catch): the answer below says it
    }
    return "unknown exception";
  } catch (...) {  // NOLINT(bugprone-empty-catch): nothing left to say it with
    return {};
  }
}

// A throwing provider is the language's bug, not the document's: reported to
// the observability sink of the document's language, if it has one.
void say_provider_threw(const Document* document, std::string_view name,
                        std::string_view what) noexcept {
  if (document == nullptr || document->language == nullptr) return;
  const CoreServices& language = *document->language;
  try {
    language.shared().observabilitySink->publish(
        {.severity = ObservationSeverity::Warning,
         .code = ObservationCode::ReferenceResolutionThrew,
         .message = "resolving the reference to '" + std::string(name) +
                    "' threw: " + std::string(what),
         .uri = document->uri,
         .languageId = std::string(language.languageMetaData.languageId)});
  } catch (...) {  // NOLINT(bugprone-empty-catch): nothing left to tell it to
  }
}

}  // namespace

RefState DefaultDocumentReferences::resolve(const detail::RefAccess& ref) const
    try {
  const auto rank = ref.handle;
  if (rank >= handles.size()) return RefState::ErrorNotFound;
  const detail::RefHandle& h = handles[rank];
  if (!h.owner) return RefState::ErrorNotFound;
  const Linker* const l = linker.load(std::memory_order_acquire);
  if (!l) return RefState::Unresolved;

  const ReferenceInfo site =
      _f.referenceInfo(h, &ref, document.load(std::memory_order_acquire));
  const Document* const at = site.getDocument();
  const bool early =
      at != nullptr &&
      at->state.load(std::memory_order_acquire) < DocumentState::ComputedScopes;
  const auto failed = [&](RefState why = RefState::ErrorNotFound) {
    if (early) return RefState::Unresolved;
    markFailed(rank);
    return why;
  };

  const auto filter = site.filter();
  const auto match = [&](const AstNodeDescription* entry) {
    if (!entry || !entry->node) return detail::kNoBranch;
    assert(entry->type == entry->node->type &&
           "a description carries the type of its node");
    return filter.branch(entry->type);
  };
  std::vector<const AstNodeDescription*> candidates;
  try {
    if (!ref.isMulti()) {
      const auto* entry = l->getCandidate(site);
      const auto which = match(entry);
      if (which == detail::kNoBranch) return failed();
      ref.node() = entry->node;
      ref.which = which;
      return RefState::Resolved;
    }
    candidates = l->getCandidates(site);
  } catch (const OperationCancelled&) {
    throw;
  } catch (...) {
    keepFailure(rank, at, site.referenceText);
    return failed(RefState::ErrorThrown);
  }

  auto& out = ref.items();
  for (const auto* entry : candidates)
    if (const auto which = match(entry); which != detail::kNoBranch)
      out.push_back({entry->node, which});
  return out.empty() ? failed() : RefState::Resolved;
} catch (const OperationCancelled&) {
  throw;
} catch (...) {
  // What leaves here is published as a failure by the resolution guard.
  markFailed(ref.handle);
  throw;
}

void DefaultDocumentReferences::forceAt(TextOffset offset,
                                        const CancellationToken& cancelToken) {
  std::vector<NameAt> sorted;
  for (const auto& name : namesIn(offset, offset, cancelToken, sorted))
    force(std::span(handles).subspan(name.rank, 1), cancelToken);
}

void DefaultDocumentReferences::visitResolved(
    std::span<const detail::RefHandle> which, const CancellationToken& token,
    ResolvedReferenceVisitor visitor) const {
  for (std::size_t i = 0; i < which.size(); ++i) {
    if ((i & 0x3ff) == 0) throwIfCancelled(token);
    forEachResolved(which[i], token, visitor);
  }
}

CURSIV_ALWAYS_INLINE inline void DefaultDocumentReferences::forEachResolved(
    const detail::RefHandle& h, const CancellationToken& token,
    const ResolvedReferenceVisitor& visitor) const {
  if (h.owner == nullptr) return;
  const auto& ref = _f.reference(h);
  if (ref.load() != RefState::Resolved) return;
  const auto name = in_document(_cst, ref.span);
  if (!ref.isMulti()) {
    if (const auto* target = ref.node())
      visitor(name.begin, name.end, *target, false);
    return;
  }
  const auto count = ref.items().size();
  for (std::size_t i = 0; i < count; ++i) {
    if ((i & 0x3f) == 0x3f) throwIfCancelled(token);
    // A visitor can unlink or move a list between targets.
    const auto& current = i ? _f.reference(h) : ref;
    if (i &&
        (current.load() != RefState::Resolved || i >= current.items().size()))
      break;
    if (const auto* target = current.items()[i].target)
      visitor(name.begin, name.end, *target, true);
  }
}

void DefaultDocumentReferences::markFailed(std::uint32_t rank) const noexcept {
  const auto bit = std::uint64_t{1} << (rank / blockSize());
  if (!(_failedBlocks.load(std::memory_order_relaxed) & bit))
    _failedBlocks.fetch_or(bit, std::memory_order_release);
}

bool DefaultDocumentReferences::anyUnresolved() const noexcept {
  return _failedBlocks.load(std::memory_order_acquire) != 0;
}

void DefaultDocumentReferences::visitUnresolved(
    const CancellationToken& token, UnresolvedReferenceVisitor visitor) const {
  auto blocks = _failedBlocks.load(std::memory_order_acquire);
  const auto width = blockSize();
  for (; blocks; blocks &= blocks - 1) {
    const auto first = std::countr_zero(blocks) * width;
    const auto end = std::min(first + width, handles.size());
    for (auto i = first; i < end; ++i) {
      if (((i - first) & 0x3ff) == 0) throwIfCancelled(token);
      forEachUnresolved(handles[i], visitor);
    }
  }
}

void DefaultDocumentReferences::forEachUnresolved(
    const detail::RefHandle& h,
    const UnresolvedReferenceVisitor& visitor) const {
  if (h.owner == nullptr) return;
  const auto& ref = _f.reference(h);
  const RefState why = detail::public_ref_state(ref.load());
  if (!hasError(why)) return;
  const auto name = in_document(_cst, ref.span);
  ReferenceInfo site =
      _f.referenceInfo(h, &ref, document.load(std::memory_order_acquire));
  if (why == RefState::ErrorThrown) {
    const std::scoped_lock lock(_failuresLock);
    const auto rank = static_cast<std::uint32_t>(&h - handles.data());
    if (const auto at = _failures.find(rank); at != _failures.end())
      site.failure = at->second;
  }
  visitor(static_cast<LinkingErrorKind>(why), name.begin, name.end, site);
}

void DefaultDocumentReferences::keepFailure(std::uint32_t rank,
                                            const Document* document,
                                            std::string_view name) const {
  auto what = what_of(std::current_exception());
  say_provider_threw(document, name, what);
  try {
    const std::scoped_lock lock(_failuresLock);
    _failures.insert_or_assign(rank, std::move(what));
  } catch (...) {  // NOLINT(bugprone-empty-catch): the diagnostic says less
  }
}

void DefaultDocumentReferences::visitIn(
    TextOffset begin, TextOffset end, const CancellationToken& token,
    ResolvedReferenceVisitor resolved,
    UnresolvedReferenceVisitor unresolved) const {
  std::vector<NameAt> sorted;
  const auto names = namesIn(begin, end, token, sorted);
  unsigned visited = 0;
  for (const auto& name : names) {
    if ((++visited & 0x3f) == 0) throwIfCancelled(token);
    forEachResolved(handles[name.rank], token, resolved);
  }
  if (anyUnresolved())
    for (const auto& name : names) {
      if ((++visited & 0x3f) == 0) throwIfCancelled(token);
      forEachUnresolved(handles[name.rank], unresolved);
    }
}

std::span<const DefaultDocumentReferences::NameAt>
DefaultDocumentReferences::namesIn(TextOffset begin, TextOffset end,
                                   const CancellationToken& token,
                                   std::vector<NameAt>& sorted) const {
  throwIfCancelled(token);
  detail::ensure_index(_indexed[_cst.translation() != nullptr], _indexMutex,
                       token, [&] { indexNames(token); });
  const auto last = std::ranges::upper_bound(_names, end, {}, &NameAt::begin);
  const auto first =
      std::ranges::lower_bound(_names.begin(), last, begin, {}, &NameAt::reach);
  const std::span window(first, last);
  unsigned steps = 0;
  const auto rank = [&](const NameAt& n) {
    if ((++steps & 0x3ff) == 0) throwIfCancelled(token);
    return n.rank;
  };
  const auto touches = [&](const NameAt& n) {
    if ((++steps & 0x3ff) == 0) throwIfCancelled(token);
    return n.begin >= begin ||
           in_document(_cst, _f.reference(handles[n.rank]).span).end >= begin;
  };
  const bool ordered = std::ranges::is_sorted(window, {}, rank);
  if (ordered && std::ranges::all_of(window, touches)) return window;

  // Nested names may leave gaps or put the matches out of rank order.
  for (const auto& n : window)
    if (touches(n)) sorted.push_back(n);
  if (!ordered) std::ranges::sort(sorted, {}, rank);
  return sorted;
}

void DefaultDocumentReferences::indexNames(
    const CancellationToken& token) const {
  std::vector<NameAt> names;
  names.reserve(handles.size());
  bool ordered = true;
  for (std::uint32_t rank = 0; rank < handles.size(); ++rank) {
    if ((rank & 0x3ff) == 0) throwIfCancelled(token);
    const auto& h = handles[rank];
    if (!h.owner) continue;
    const auto span = in_document(_cst, _f.reference(h).span);
    if (!names.empty() && span.begin < names.back().begin) ordered = false;
    names.push_back({span.begin, span.end, rank});
  }
  unsigned steps = 0;
  if (!ordered)
    std::ranges::sort(names, {}, [&](const NameAt& name) {
      if ((++steps & 0x3ff) == 0) throwIfCancelled(token);
      return name.begin;
    });
  TextOffset reach = 0;
  for (auto& n : names) {
    if ((++steps & 0x3ff) == 0) throwIfCancelled(token);
    reach = std::max(reach, n.reach);
    n.reach = reach;
  }
  _names.swap(names);
}

void DefaultDocumentReferences::reset() noexcept {
  for (const detail::RefHandle& h : handles) {
    if (!h.owner) continue;
    const auto& ref = _f.reference(h);
    ref.clear();
    std::atomic_ref(ref.state).store(RefState::Unresolved,
                                     std::memory_order_release);
  }
  _failedBlocks.store(0, std::memory_order_release);
  const std::scoped_lock lock(_failuresLock);
  _failures.clear();
}

}  // namespace cursiv
