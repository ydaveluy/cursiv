#include "cursiv/formatting/FormattingAction.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

#include "cursiv/formatting/LineTerminator.hpp"
#include "cursiv/syntax-tree/CstNode.hpp"
#include "cursiv/utils/Cancellation.hpp"

namespace cursiv {

namespace detail {

FormattingActions::FormattingActions(NodeCount records,
                                     const CancellationToken& token)
    : _cancelToken(token) {
  constexpr std::size_t kBatch = 64 * 1024;
  const auto slots = std::size_t{records} * 2;
  _at.reserve(slots);
  while (_at.size() < slots) {
    throwIfCancelled(token);
    _at.resize(std::min(slots, _at.size() + kBatch), kNoAction);
  }
}

void FormattingActions::collect(std::span<const NodeId> nodes,
                                FormattingMode mode,
                                const FormattingAction& action) {
  throwIfCancelled(cancelToken());
  const auto added = static_cast<std::uint32_t>(_pool.size());
  _pool.push_back(action);
  for (const NodeId node : nodes) {
    const std::size_t k = key(node, mode);
    if (k >= _at.size()) continue;
    std::uint32_t& slot = _at[k];
    if (slot == kNoAction ||
        _pool[slot].options.priority <= action.options.priority)
      slot = added;
  }
}

}  // namespace detail

FormattingRegion& FormattingRegion::prepend(const FormattingAction& action) {
  if (!empty())
    _actions->collect(nodes(), detail::FormattingMode::Prepend, action);
  return *this;
}

FormattingRegion& FormattingRegion::append(const FormattingAction& action) {
  if (!empty())
    _actions->collect(nodes(), detail::FormattingMode::Append, action);
  return *this;
}

FormattingRegion& FormattingRegion::surround(const FormattingAction& action) {
  prepend(action);
  append(action);
  return *this;
}

std::size_t FormattingRegion::normalizeIndex(
    std::ptrdiff_t index) const noexcept {
  const auto size = static_cast<std::ptrdiff_t>(nodes().size());
  if (index < 0) return static_cast<std::size_t>(std::max(size + index, {}));
  return static_cast<std::size_t>(std::min(index, size));
}

FormattingRegion FormattingRegion::slice(std::ptrdiff_t start) const {
  return slice(start, static_cast<std::ptrdiff_t>(nodes().size()));
}

FormattingRegion FormattingRegion::slice(std::ptrdiff_t start,
                                         std::ptrdiff_t end) const {
  const std::size_t from = normalizeIndex(start);
  const std::size_t to = normalizeIndex(end);
  if (from >= to) return {};
  const std::span<const NodeId> kept = nodes().subspan(from, to - from);
  if (kept.size() == 1) return FormattingRegion(kept.front(), _actions);
  return FormattingRegion(std::vector<NodeId>(kept.begin(), kept.end()),
                          _actions);
}

std::string_view HiddenNodeFormatter::text() const noexcept {
  const CstNode& node = (*_cst)[_node];
  return _cst->text().substr(
      node.begin, detail::outside_crlf(_cst->text(), node.end) - node.begin);
}

}  // namespace cursiv
