// The workspace the tests of this example share.
#pragma once

#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "cursiv/ValidationResult.hpp"
#include "cursiv/workspace/BuildOptions.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/DocumentBuilder.hpp"
#include "cursiv/workspace/DocumentFactory.hpp"
#include "cursiv/workspace/Documents.hpp"
#include "requirements/CoreModule.hpp"

namespace support {

// One `.req` and the `.tst` files that cover it, seen at once: the coverage
// answer is the workspace's, so a document built alone would answer a different
// one.
struct World {
  req::RequirementsCoreLanguage services = req::create_core_services();
  req::RequirementsSharedCoreServices& shared = *services.shared;
  std::vector<std::shared_ptr<cursiv::Document>> opened;

  void add(const std::string& uri, std::string text) {
    auto document = shared.documentFactory->fromString(std::move(text), uri,
                                                       cursiv::kNoCancel);
    shared.documents->addDocument(document);
    opened.push_back(std::move(document));
  }

  void build(const cursiv::BuildOptions& options = {}) const {
    std::vector<cursiv::Document*> set;
    set.reserve(opened.size());
    for (const std::shared_ptr<cursiv::Document>& document : opened)
      set.push_back(document.get());
    shared.documentBuilder->build(set, cursiv::kNoCancel, options);
  }

  // What one of the built documents reported, in the shape the checks read it.
  [[nodiscard]] cursiv::test::ValidationResult said(
      const std::string& uri) const {
    std::shared_ptr<cursiv::Document> document =
        shared.documents->getDocument(uri);
    return cursiv::test::ValidationResult{
        {}, document->diagnostics, std::move(document)};
  }
};

}  // namespace support
