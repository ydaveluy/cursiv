// What the tests of a build and of a workspace scan share.
#pragma once

#include <atomic>
#include <chrono>
#include <future>
#include <string>
#include <string_view>
#include <vector>

#include "cursiv/AstAssertions.hpp"
#include "cursiv/services/CoreServices.hpp"
#include "cursiv/syntax-tree/AstNode.hpp"
#include "cursiv/text/TextRange.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/validation/Diagnostic.hpp"
#include "cursiv/validation/ValidationAcceptor.hpp"
#include "cursiv/validation/ValidationCategory.hpp"
#include "cursiv/validation/ValidationRegistry.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/FileSystemProvider.hpp"
#include "cursiv/workspace/MemoryFileSystemProvider.hpp"
#include "workspace/core/ast.hpp"

namespace support {

// What the first feature of a document refers to.
inline const cursiv::AstNode* referenced_type(
    const cursiv::Document& document) {
  const auto* feature = cursiv::test::findNode<ws::ast::Feature>(document);
  return feature != nullptr ? feature->type.get() : nullptr;
}

// The document that declares it.
inline const cursiv::Document* target_document(
    const cursiv::Document& document) {
  const auto* type = referenced_type(document);
  return type != nullptr ? type->getDocument() : nullptr;
}

// A slow check that reports every document.
inline void add_slow_check(const cursiv::CoreServices& language) {
  language.validationRegistry->registerAfterDocument(
      [](const cursiv::Document&, cursiv::ValidationAcceptor& accept,
         const cursiv::CancellationToken&) {
        accept.diagnostic(cursiv::TextRange{0, 0},
                          cursiv::DiagnosticSeverity::Warning,
                          "slow check ran");
      },
      &cursiv::kSlow);
}

// Files in memory, where one file or folder cannot be read.
struct RefusingFiles : cursiv::MemoryFileSystemProvider {
  std::string refused;
  std::string readFile(std::string_view uri) const override {
    if (uri == refused) throw cursiv::FileSystemError("refused");
    return MemoryFileSystemProvider::readFile(uri);
  }
  std::vector<cursiv::FileSystemNode> readDirectory(
      std::string_view uri) const override {
    if (uri == refused) throw cursiv::FileSystemError("refused");
    return MemoryFileSystemProvider::readDirectory(uri);
  }
};

// Two calls that must overlap. Each waits for the other, five seconds at most:
// a serial run is reported and does not hang.
class Meeting {
 public:
  std::atomic<unsigned> calls{0};
  std::atomic<bool> overlapped{true};
  void join() {
    if (calls.fetch_add(1) == 1) _both.set_value();
    if (_ready.wait_for(std::chrono::seconds(5)) != std::future_status::ready)
      overlapped = false;
  }

 private:
  std::promise<void> _both;
  std::shared_future<void> _ready = _both.get_future().share();
};

}  // namespace support
