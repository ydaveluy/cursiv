#pragma once

#include <memory>
#include <utility>

#include "cursiv/services/CoreServices.hpp"
#include "cursiv/services/ServiceRegistry.hpp"
#include "cursiv/services/SharedCoreServices.hpp"
#include "cursiv/workspace/FileSystemProvider.hpp"

// How a language is built and registered: only the two containers and the
// module that fills them differ between languages.

namespace cursiv {

// A workspace holding one language. The reference is into the registry that
// `shared` owns: it dies with it.
template <class TServices, class TShared>
struct CoreLanguage {
  std::unique_ptr<TShared> shared;
  TServices& language;
};

// Registers the language in an existing workspace, whose shared services must
// be a `TShared`: the defaults, then the module. The module names the language:
// its metadata comes from the grammar.
template <class TServices, class TShared, void (*install)(TServices&)>
TServices& registerLanguage(SharedCoreServices& sharedServices) {
  auto services =
      std::make_unique<TServices>(dynamic_cast<TShared&>(sharedServices));
  installDefaultCoreServices(*services);
  install(*services);
  TServices& language = *services;
  sharedServices.serviceRegistry->registerServices(std::move(services));
  return language;
}

// A new workspace with this one language; without `files` it gets the empty
// file system provider.
template <class TServices, class TShared, void (*install)(TServices&)>
[[nodiscard]] CoreLanguage<TServices, TShared> createLanguage(
    std::unique_ptr<FileSystemProvider> files = nullptr) {
  auto shared = std::make_unique<TShared>();
  shared->fileSystemProvider = std::move(files);
  installDefaultSharedCoreServices(*shared);
  TServices& language = registerLanguage<TServices, TShared, install>(*shared);
  return {std::move(shared), language};
}

}  // namespace cursiv
