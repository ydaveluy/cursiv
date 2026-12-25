// What the tests of this example share: a workspace that validates one text,
// and one whose files the test writes.
#pragma once

#include <algorithm>
#include <cstddef>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "cursiv/Check.hpp"
#include "cursiv/ExpectDiagnosticOptions.hpp"
#include "cursiv/ValidationHelper.hpp"
#include "cursiv/ValidationResult.hpp"
#include "cursiv/services/CoreLanguage.hpp"
#include "cursiv/validation/Diagnostic.hpp"
#include "cursiv/workspace/DocumentBuilder.hpp"
#include "cursiv/workspace/Documents.hpp"
#include "cursiv/workspace/MemoryFileSystemProvider.hpp"
#include "domainmodel/CoreServices.hpp"

namespace support {

using Services = dm::DomainModelCoreServices;
using Shared = dm::DomainModelSharedCoreServices;

inline constexpr std::string_view kCycle =
    "The inheritance chain contains a cycle.";

struct World {
  cursiv::CoreLanguage<Services, Shared> services =
      cursiv::createLanguage<Services, Shared, dm::install_core_module>();

  [[nodiscard]] cursiv::test::ValidationResult validate(
      std::string text) const {
    return cursiv::test::validationHelper(services.language, std::move(text));
  }
};

// How many findings carry that message, whatever else they carry.
inline std::size_t count(const cursiv::test::ValidationResult& said,
                         std::string_view message) {
  return cursiv::test::filterByOptions(said, {.message = std::string(message)})
      .size();
}

// A workspace on a disk the test writes: each write is reported as an editor
// saving those files would report it.
struct Disk {
  cursiv::MemoryFileSystemProvider* files = nullptr;
  cursiv::CoreLanguage<Services, Shared> services = make(files);

  static cursiv::CoreLanguage<Services, Shared> make(
      cursiv::MemoryFileSystemProvider*& files) {
    auto disk = std::make_unique<cursiv::MemoryFileSystemProvider>();
    files = disk.get();
    return cursiv::createLanguage<Services, Shared, dm::install_core_module>(
        std::move(disk));
  }

  void write(const std::vector<std::pair<std::string, std::string>>& written) {
    std::vector<std::string_view> uris;
    for (const auto& [uri, text] : written) {
      files->addFile(uri, text);
      uris.emplace_back(uri);
    }
    services.shared->documentBuilder->update(uris, {}, cursiv::kNoCancel);
  }

  [[nodiscard]] std::size_t cycles(std::string_view uri) const {
    const auto document = services.shared->documents->getDocument(uri);
    CHECK(document != nullptr);
    if (document == nullptr) return 0;
    return static_cast<std::size_t>(std::ranges::count_if(
        document->diagnostics,
        [](const cursiv::Diagnostic& d) { return d.message == kCycle; }));
  }
};

inline constexpr std::string_view kA = "file:///a.dmodel";
inline constexpr std::string_view kB = "file:///b.dmodel";
inline constexpr std::string_view kC = "file:///c.dmodel";

}  // namespace support
