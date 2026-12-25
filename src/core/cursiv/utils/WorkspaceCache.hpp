#pragma once

#include <array>
#include <functional>
#include <optional>
#include <span>
#include <stdexcept>
#include <string_view>

#include "cursiv/services/SharedCoreServices.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/utils/SimpleCache.hpp"
#include "cursiv/workspace/DocumentBuilder.hpp"
#include "cursiv/workspace/DocumentState.hpp"

namespace cursiv {

struct Document;

// A cache for the whole workspace, emptied by every build: at the update and as
// a tree goes, or, with `state`, as a document goes back below it and again
// once its listeners hear it. Pass the state the provider reads, such as
// `Linked` for a cache read by a validator.
//
// WorkspaceCache<V> holds one value, without a key. get(provider) returns a
// copy; withValue(provider, consumer) passes a reference that must not outlive
// the consumer.
template <class K, class V = void, class Hash = std::hash<K>,
          class KeyEqual = std::equal_to<K>>
class WorkspaceCache : public SimpleCache<K, V, Hash, KeyEqual> {
 public:
  // Deleting a document always empties the cache at once.
  explicit WorkspaceCache(SharedCoreServices& sharedServices,
                          std::optional<DocumentState> state = std::nullopt);

  WorkspaceCache(const WorkspaceCache&) = delete;
  WorkspaceCache& operator=(const WorkspaceCache&) = delete;

 private:
  std::array<Subscription, 3> _subscriptions;
};

template <class K, class V, class Hash, class KeyEqual>
WorkspaceCache<K, V, Hash, KeyEqual>::WorkspaceCache(
    SharedCoreServices& sharedServices, std::optional<DocumentState> state) {
  // `Changed` is never published: a cache waiting for it would never empty.
  if (state == DocumentState::Changed)
    throw std::invalid_argument(
        "cursiv: a WorkspaceCache state must be one a build reaches, not "
        "Changed");
  DocumentBuilder* const builder = sharedServices.documentBuilder.get();
  if (builder == nullptr)
    throw std::logic_error(
        "cursiv: a WorkspaceCache is built once the shared services hold their "
        "document builder, which empties it");
  if (state.has_value())
    _subscriptions[0] = builder->onBuildPhase(
        *state, [this](std::span<Document* const>, const CancellationToken&) {
          this->clear();
        });
  _subscriptions[1] =
      builder->onReset([this, kept = state.value_or(DocumentState::Parsed)](
                           const Document&, DocumentState reached) {
        if (reached < kept) this->clear();
      });
  // A deleted document reaches no state, so it empties the cache here.
  _subscriptions[2] =
      builder->onUpdate([this, stateless = !state.has_value()](
                            std::span<const std::string_view>,
                            std::span<const std::string_view> deleted) {
        if (stateless || !deleted.empty()) this->clear();
      });
}

}  // namespace cursiv
