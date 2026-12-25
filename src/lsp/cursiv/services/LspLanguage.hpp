#pragma once

#include <memory>
#include <utility>

#include "cursiv/services/CoreLanguage.hpp"
#include "cursiv/services/CoreServices.hpp"
#include "cursiv/services/LspServices.hpp"
#include "cursiv/services/ServiceRegistry.hpp"
#include "cursiv/services/SharedCoreServices.hpp"
#include "cursiv/services/SharedLspServices.hpp"
#include "cursiv/workspace/FileSystemProvider.hpp"

// How a language is built and registered for the language server: as in
// `CoreLanguage.hpp`, with the LSP defaults and the LSP module on top.

namespace cursiv {

// Registers the language in an existing workspace, whose shared services must
// be a `TShared`: the core defaults and module, then the LSP ones.
template <class TServices, class TShared, auto installCore, auto installLsp>
TServices& registerLspLanguage(SharedCoreServices& sharedServices) {
  auto services =
      std::make_unique<TServices>(dynamic_cast<TShared&>(sharedServices));
  installDefaultCoreServices(*services);
  installCore(*services);
  installDefaultLspServices(*services);
  installLsp(*services);
  TServices& language = *services;
  sharedServices.serviceRegistry->registerServices(std::move(services));
  return language;
}

// A new workspace with this one language; without `files` it gets the empty
// file system provider.
template <class TServices, class TShared, auto installCore, auto installLsp>
[[nodiscard]] CoreLanguage<TServices, TShared> createLspLanguage(
    std::unique_ptr<FileSystemProvider> files = nullptr) {
  auto shared = std::make_unique<TShared>();
  shared->fileSystemProvider = std::move(files);
  installDefaultSharedLspServices(*shared);
  TServices& language =
      registerLspLanguage<TServices, TShared, installCore, installLsp>(*shared);
  return {std::move(shared), language};
}

}  // namespace cursiv
