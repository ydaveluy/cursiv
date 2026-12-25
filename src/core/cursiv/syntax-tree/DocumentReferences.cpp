#include "cursiv/syntax-tree/DocumentReferences.hpp"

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
#include "cursiv/workspace/LanguageServiceError.hpp"

namespace cursiv {

namespace {

// A reference's span at the document's offsets: a translation moves it as it
// moved the tree.
TextRange in_document(const Cst& cst, TextRange span) noexcept {
  const SourceTranslation* const translation = cst.translation();
  return translation != nullptr ? translation->original(span) : span;
}

// A language's bug is not the document's: reported to the observability sink
// of the document's language, if it has one.
void warn(const Document* document, ObservationCode code, std::string_view name,
          std::string_view what, std::string_view detail = {}) noexcept {
  if (document == nullptr || document->language == nullptr) return;
  const CoreServices& language = *document->language;
  try {
    language.shared().observabilitySink->publish(
        {.severity = ObservationSeverity::Warning,
         .code = code,
         .message = "resolving the reference to '" + std::string(name) + "' " +
                    std::string(what) + std::string(detail),
         .uri = document->uri,
         .languageId = std::string(language.languageMetaData.languageId)});
  } catch (...) {  // NOLINT(bugprone-empty-catch): nothing left to tell it to
  }
}

}  // namespace

RefState DocumentReferences::resolve(const detail::RefAccess& ref) const {
  const auto rank = ref.handle;
  if (rank >= handles.size()) return RefState::ErrorNotFound;
  const detail::RefHandle& h = handles[rank];
  if (!h.owner) return RefState::ErrorNotFound;
  const Document* const at = document.load(std::memory_order_acquire);
  const ReferenceInfo site = _f.referenceInfo(h, &ref, at);
  if (!at) {
    warn(site.getDocument(), ObservationCode::ScopeReadBeforeComputed,
         site.referenceText, "before scopes were computed");
    return lookupFailure(rank, RefState::Unresolved);
  }

  const Linker& linker = *at->language->linker;
  const auto filter = site.filter();
  const auto match = [&](const AstNodeDescription* entry) {
    if (!entry || !entry->node) return detail::kNoBranch;
    assert(entry->type == entry->node->type &&
           "a description carries the type of its node");
    return filter.branch(entry->type);
  };
  try {
    if (!ref.isMulti()) {
      const auto* entry = linker.getCandidate(site);
      const auto which = match(entry);
      if (which == detail::kNoBranch)
        return lookupFailure(rank, RefState::ErrorNotFound);
      ref.node() = entry->node;
      ref.which = which;
      return RefState::Resolved;
    }
    auto& out = ref.items();
    for (const auto* entry : linker.getCandidates(site))
      if (const auto which = match(entry); which != detail::kNoBranch)
        out.push_back({entry->node, which});
    return out.empty() ? lookupFailure(rank, RefState::ErrorNotFound)
                       : RefState::Resolved;
  } catch (const OperationCancelled&) {
    throw;
  } catch (...) {
    ref.clear();
    keepFailure(rank, at, site.referenceText);
    return lookupFailure(rank, RefState::ErrorThrown);
  }
}

void DocumentReferences::forceAt(TextOffset offset,
                                 const CancellationToken& cancelToken) {
  std::vector<NameAt> sorted;
  for (const auto& name : namesIn(offset, offset, cancelToken, sorted))
    resolveAll(std::span(handles).subspan(name.rank, 1), cancelToken, false);
}

void DocumentReferences::visitResolved(std::span<const detail::RefHandle> which,
                                       const CancellationToken& token,
                                       ResolvedReferenceVisitor visitor) const {
  unsigned visited = 0;
  for (const auto& h : which) {
    if ((visited++ & 0x3ff) == 0) throwIfCancelled(token);
    forEachResolved(h, token, visitor);
  }
}

CURSIV_ALWAYS_INLINE inline void DocumentReferences::forEachResolved(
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

bool DocumentReferences::anyUnresolved() const noexcept {
  return _failedBlocks.load(std::memory_order_acquire) != 0;
}

void DocumentReferences::visitUnresolved(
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

void DocumentReferences::forEachUnresolved(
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

void DocumentReferences::keepFailure(std::uint32_t rank,
                                     const Document* document,
                                     std::string_view name) const {
  auto what = detail::what_of(std::current_exception());
  warn(document, ObservationCode::ReferenceResolutionThrew, name,
       "threw: ", what);
  try {
    const std::scoped_lock lock(_failuresLock);
    _failures.insert_or_assign(rank, std::move(what));
  } catch (...) {  // NOLINT(bugprone-empty-catch): the diagnostic says less
  }
}

void DocumentReferences::visitIn(TextOffset begin, TextOffset end,
                                 const CancellationToken& token,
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

std::vector<const AstNode*> DocumentReferences::targetsWith(
    const AstNode& target, TextRange name, bool multi,
    const CancellationToken& token) const {
  std::vector<NameAt> sorted;
  std::vector<const AstNode*> targets;
  for (const auto& at : namesIn(name.begin, name.begin, token, sorted)) {
    targets.clear();
    bool holds = false;
    forEachResolved(
        handles[at.rank], token,
        [&](TextOffset begin, TextOffset end, const AstNode& to, bool several) {
          if (begin != name.begin || end != name.end || several != multi)
            return;
          targets.push_back(&to);
          holds = holds || &to == &target;
        });
    if (holds) return targets;
  }
  return {};
}

std::span<const DocumentReferences::NameAt> DocumentReferences::namesIn(
    TextOffset begin, TextOffset end, const CancellationToken& token,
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

void DocumentReferences::indexNames(const CancellationToken& token) const {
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

void DocumentReferences::reset() noexcept {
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
