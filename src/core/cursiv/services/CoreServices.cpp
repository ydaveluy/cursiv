#include "cursiv/services/CoreServices.hpp"

#include <memory>
#include <string_view>

#include "cursiv/documentation/DefaultCommentProvider.hpp"
#include "cursiv/documentation/DefaultDocumentationProvider.hpp"
#include "cursiv/grammar/GrammarSource.hpp"  // NOLINT(misc-include-cleaner)
#include "cursiv/parser/DefaultParserErrorMessageProvider.hpp"
#include "cursiv/parser/Parser.hpp"
#include "cursiv/references/DefaultLinker.hpp"
#include "cursiv/references/DefaultNameProvider.hpp"
#include "cursiv/references/DefaultReferences.hpp"
#include "cursiv/references/DefaultScopeComputation.hpp"
#include "cursiv/references/DefaultScopeProvider.hpp"
#include "cursiv/syntax-tree/AstReflection.hpp"
#include "cursiv/syntax-tree/SourceTranslation.hpp"  // NOLINT(misc-include-cleaner)
#include "cursiv/validation/DefaultDocumentValidator.hpp"
#include "cursiv/validation/DefaultValidationRegistry.hpp"
#include "cursiv/workspace/DefaultReferenceDescriptionProvider.hpp"

namespace cursiv {

CoreServices::CoreServices(SharedCoreServices& sharedServices) noexcept
    : _shared(std::addressof(sharedServices)) {}

CoreServices::CoreServices() noexcept = default;

CoreServices::~CoreServices() noexcept = default;

std::string_view CoreServices::firstMissingService() const {
  if (languageMetaData.languageId.empty()) return "languageMetaData";
  if (parser == nullptr) return "parser";
  if (astReflection == nullptr) return "astReflection";
  if (nameProvider == nullptr) return "nameProvider";
  if (referenceDescriptionProvider == nullptr)
    return "referenceDescriptionProvider";
  if (scopeComputation == nullptr) return "scopeComputation";
  if (scopeProvider == nullptr) return "scopeProvider";
  if (linker == nullptr) return "linker";
  if (references == nullptr) return "references";
  if (documentationProvider == nullptr) return "documentationProvider";
  if (commentProvider == nullptr) return "commentProvider";
  if (parserErrorMessageProvider == nullptr)
    return "parserErrorMessageProvider";
  if (validationRegistry == nullptr) return "validationRegistry";
  if (documentValidator == nullptr) return "documentValidator";
  return {};
}

void installDefaultCoreServices(CoreServices& services) {
  if (services.parserErrorMessageProvider == nullptr)
    services.parserErrorMessageProvider =
        std::make_unique<DefaultParserErrorMessageProvider>();
  if (services.scopeProvider == nullptr)
    services.scopeProvider = std::make_unique<DefaultScopeProvider>(services);
  if (services.nameProvider == nullptr)
    services.nameProvider = std::make_unique<DefaultNameProvider>(services);
  if (services.validationRegistry == nullptr)
    services.validationRegistry =
        std::make_unique<DefaultValidationRegistry>(services);
  if (services.documentValidator == nullptr)
    services.documentValidator =
        std::make_unique<DefaultDocumentValidator>(services);
  if (services.linker == nullptr)
    services.linker = std::make_unique<DefaultLinker>(services);
  if (services.scopeComputation == nullptr)
    services.scopeComputation =
        std::make_unique<DefaultScopeComputation>(services);
  if (services.referenceDescriptionProvider == nullptr)
    services.referenceDescriptionProvider =
        std::make_unique<DefaultReferenceDescriptionProvider>(services);
  if (services.references == nullptr)
    services.references = std::make_unique<DefaultReferences>(services);
  if (services.documentationProvider == nullptr)
    services.documentationProvider =
        std::make_unique<DefaultDocumentationProvider>(services);
  if (services.commentProvider == nullptr)
    services.commentProvider =
        std::make_unique<DefaultCommentProvider>(services);
}

}  // namespace cursiv
