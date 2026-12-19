// A test workspace set up as a host does: default shared services over an
// empty file system, then languages, documents and an observation sink.
#pragma once

#include <atomic>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "cursiv/observability/ObservabilitySink.hpp"
#include "cursiv/parser/Parser.hpp"
#include "cursiv/services/CoreServices.hpp"
#include "cursiv/services/LanguageMetaData.hpp"
#include "cursiv/services/LspServices.hpp"
#include "cursiv/services/ServiceRegistry.hpp"
#include "cursiv/services/SharedCoreServices.hpp"
#include "cursiv/services/SharedLspServices.hpp"
#include "cursiv/syntax-tree/AstReflection.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/DocumentBuilder.hpp"
#include "cursiv/workspace/DocumentFactory.hpp"
#include "cursiv/workspace/Documents.hpp"

namespace support {

// `tweak` replaces services after the defaults are installed, before the
// language is registered.
template <class Services, class Shared>
Services& add_language(Shared& shared, cursiv::LanguageMetaData meta,
                       std::unique_ptr<cursiv::Parser> parser,
                       std::unique_ptr<cursiv::AstReflection> reflection,
                       const std::function<void(Services&)>& tweak = {}) {
  auto language = std::make_unique<Services>(shared);
  language->languageMetaData = std::move(meta);
  language->parser = std::move(parser);
  language->astReflection = std::move(reflection);
  if constexpr (std::is_base_of_v<cursiv::LspServices, Services>)
    cursiv::installDefaultLspServices(*language);
  else
    cursiv::installDefaultCoreServices(*language);
  if (tweak) tweak(*language);
  Services& added = *language;
  shared.serviceRegistry->registerServices(std::move(language));
  return added;
}

// Adds a document without building it.
inline cursiv::Document* add(const cursiv::SharedCoreServices& shared,
                             std::string_view uri, std::string text) {
  auto document = shared.documentFactory->fromString(std::move(text), uri,
                                                     cursiv::kNoCancel);
  cursiv::Document* const raw = document.get();
  shared.documents->addDocument(std::move(document));
  return raw;
}

// Adds a document and builds it alone.
inline cursiv::Document* built(const cursiv::SharedCoreServices& shared,
                               std::string_view uri, std::string text) {
  cursiv::Document* const set[] = {add(shared, uri, std::move(text))};
  shared.documentBuilder->build(set, cursiv::kNoCancel);
  return set[0];
}

// Adds documents and builds them together, so references resolve across them.
inline std::vector<cursiv::Document*> built(
    const cursiv::SharedCoreServices& shared,
    std::vector<std::pair<std::string, std::string>> sources) {
  std::vector<cursiv::Document*> documents;
  for (auto& [uri, text] : sources)
    documents.push_back(add(shared, uri, std::move(text)));
  shared.documentBuilder->build(documents, cursiv::kNoCancel);
  return documents;
}

// One parser per generated module, made on first use and shared.
template <auto Create>
const cursiv::Parser& parser_of() {
  static const std::unique_ptr<cursiv::Parser> parser = Create();
  return *parser;
}

// A parser that hands every parse on, and counts them.
class CountingParser final : public cursiv::Parser {
 public:
  explicit CountingParser(std::unique_ptr<const cursiv::Parser> parser)
      : _parser(std::move(parser)) {}
  const cursiv::Grammar& getGrammar() const noexcept override {
    return _parser->getGrammar();
  }
  cursiv::ParseResult parse(
      std::string_view text,
      const cursiv::CancellationToken& token) const override {
    ++calls;
    return _parser->parse(text, token);
  }
  mutable std::atomic<unsigned> calls{0};

 private:
  std::unique_ptr<const cursiv::Parser> _parser;
};

// An observation sink that keeps every observation.
struct CaptureSink final : cursiv::ObservabilitySink {
  std::vector<cursiv::Observation> seen;
  void publish(const cursiv::Observation& observation) noexcept override {
    try {
      seen.push_back(observation);
    } catch (...) {
    }
  }
};

// Replaces the sink of `shared` with a CaptureSink and returns it.
inline CaptureSink& capture_observations(cursiv::SharedCoreServices& shared) {
  auto sink = std::make_unique<CaptureSink>();
  CaptureSink& kept = *sink;
  shared.observabilitySink = std::move(sink);
  return kept;
}

template <class Shared = cursiv::SharedCoreServices>
struct World {
  Shared shared;

  World() {
    if constexpr (std::is_base_of_v<cursiv::SharedLspServices, Shared>)
      cursiv::installDefaultSharedLspServices(shared);
    else
      cursiv::installDefaultSharedCoreServices(shared);
  }

  cursiv::Document* add(std::string_view uri, std::string text) const {
    return support::add(shared, uri, std::move(text));
  }
  cursiv::Document* built(std::string_view uri, std::string text) const {
    return support::built(shared, uri, std::move(text));
  }
  std::vector<cursiv::Document*> built(
      std::vector<std::pair<std::string, std::string>> sources) const {
    return support::built(shared, std::move(sources));
  }
};

}  // namespace support
