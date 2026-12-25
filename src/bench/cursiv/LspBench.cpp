#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include "cursiv/LanguageBench.hpp"
#include "cursiv/actions/CodeActionProvider.hpp"
#include "cursiv/actions/CodeLensProvider.hpp"
#include "cursiv/actions/DocumentLinkProvider.hpp"
#include "cursiv/actions/LspDiagnostic.hpp"
#include "cursiv/completion/CompletionProvider.hpp"
#include "cursiv/formatting/Formatter.hpp"
#include "cursiv/hierarchy/CallHierarchyProvider.hpp"
#include "cursiv/hierarchy/TypeHierarchyProvider.hpp"
#include "cursiv/hover/HoverProvider.hpp"
#include "cursiv/navigation/DeclarationProvider.hpp"
#include "cursiv/navigation/DefinitionProvider.hpp"
#include "cursiv/navigation/DocumentHighlightProvider.hpp"
#include "cursiv/navigation/ImplementationProvider.hpp"
#include "cursiv/navigation/ReferencesProvider.hpp"
#include "cursiv/navigation/RenameProvider.hpp"
#include "cursiv/navigation/TypeDefinitionProvider.hpp"
#include "cursiv/protocol/Types.hpp"
#include "cursiv/ranges/FoldingRangeProvider.hpp"
#include "cursiv/ranges/SelectionRangeProvider.hpp"
#include "cursiv/rpc/RequestError.hpp"
#include "cursiv/semantic/InlayHintProvider.hpp"
#include "cursiv/semantic/SemanticTokenProvider.hpp"
#include "cursiv/semantic/SignatureHelpProvider.hpp"
#include "cursiv/symbols/DocumentSymbolProvider.hpp"
#include "cursiv/symbols/WorkspaceSymbolProvider.hpp"
#include "cursiv/syntax-tree/Cst.hpp"
#include "cursiv/syntax-tree/CstLeaf.hpp"
#include "cursiv/text/Position.hpp"
#include "cursiv/text/Range.hpp"

namespace cursiv::bench::detail {
namespace {

template <class T>
std::size_t result_count(const T& result) {
  if constexpr (requires { result.size(); })
    return result.size();
  else if constexpr (requires { result.items.size(); })
    return result.items.size();
  else if constexpr (requires { result.data.size(); })
    return result.data.size() / 5;
  else if constexpr (requires { result.signatures.size(); })
    return result.signatures.size();
  else
    return 1;
}

template <class T>
std::size_t result_count(const std::optional<T>& result) {
  return result ? result_count(*result) : 0;
}

// One warmup per probe, then record every repetition. Reply counts are read
// after stopping the clock; destruction is also outside that interval.
template <class Action>
void measure(Row& row, const char* name, bool installed, int iterations,
             std::size_t probes, Action action) {
  ServiceMeasurement result;
  result.name = name;
  if (installed) {
    result.probes = probes;
    for (std::size_t probe = 0; probe < probes; ++probe) {
      (void)action(probe);
      for (int i = 0; i < iterations; ++i) {
        const auto start = std::chrono::steady_clock::now();
        const auto reply = action(probe);
        const double elapsed = ms_since(start);
        result.record(elapsed);
        if (i == 0) result.results += result_count(reply);
      }
    }
  }
  row.lsp.push_back(std::move(result));
}

// Up to nine evenly spaced token starts, then the end of the document for
// completion. Conversion to UTF-16 is outside the clock.
std::vector<Position> positions(const Document& document, std::size_t tokens) {
  const Cst& cst = document.parseResult.cst();
  const auto count = std::min<std::size_t>(tokens, 9);
  const auto rank_of = [&](std::size_t i) {
    return count == 1 ? 0 : i * (tokens - 1) / (count - 1);
  };
  std::vector<Position> result;
  std::size_t rank = 0;
  cst.visitLeaves([&](const CstLeaf& leaf) {
    if (!is_token(leaf)) return;
    if (result.size() < count && rank_of(result.size()) == rank)
      result.push_back(
          document.textDocument().positionAt(leaf.begin, cursiv::kNoCancel));
    ++rank;
  });
  const auto text = document.textDocument().getText();
  result.push_back(document.textDocument().positionAt(
      static_cast<TextOffset>(text.size()), cursiv::kNoCancel));
  return result;
}

}  // namespace

void lsp_stages(int iterations, SharedLspServices& shared,
                const LspServices& services, const Document& document,
                Row& row) {
  const auto carets = positions(document, row.tokens);
  // What an editor asks a range request for: the lines a screen shows, here
  // eighty from the middle of the document.
  const std::uint32_t lines =
      document.textDocument().lineCount(cursiv::kNoCancel);
  const std::uint32_t top = lines > 80 ? (lines - 80) / 2 : 0;
  const Range range{Position{top, 0}, Position{std::min(lines, top + 80), 0}};
  const auto n = carets.size();
  const auto once = [&](const char* name, bool installed, auto action) {
    measure(row, name, installed, iterations, 1, action);
  };
  const auto sweep = [&](const char* name, bool installed, auto action) {
    measure(row, name, installed, iterations, n, action);
  };

  once("documentSymbol", services.documentSymbolProvider != nullptr,
       [&](std::size_t) {
         return services.documentSymbolProvider->getSymbols(document,
                                                            cursiv::kNoCancel);
       });
  once("workspace/symbol", shared.workspaceSymbolProvider != nullptr,
       [&](std::size_t) {
         return shared.workspaceSymbolProvider->getSymbols("",
                                                           cursiv::kNoCancel);
       });
  once("foldingRange", services.foldingRangeProvider != nullptr,
       [&](std::size_t) {
         return services.foldingRangeProvider->getFoldingRanges(
             document, cursiv::kNoCancel);
       });
  once("selectionRange", services.selectionRangeProvider != nullptr,
       [&](std::size_t) {
         return services.selectionRangeProvider->getSelectionRanges(
             document, carets, cursiv::kNoCancel);
       });
  lsp::SemanticTokensParams colours;
  colours.textDocument.uri = document.uri;
  lsp::SemanticTokensRangeParams coloursRange;
  coloursRange.textDocument = colours.textDocument;
  coloursRange.range = range;
  once("semanticTokens/full", services.semanticTokenProvider != nullptr,
       [&](std::size_t) {
         return services.semanticTokenProvider->semanticHighlight(
             document, colours, cursiv::kNoCancel);
       });
  once("semanticTokens/range", services.semanticTokenProvider != nullptr,
       [&](std::size_t) {
         return services.semanticTokenProvider->semanticHighlightRange(
             document, coloursRange, cursiv::kNoCancel);
       });

  lsp::DocumentFormattingParams format;
  format.textDocument = colours.textDocument;
  format.options.tabSize = 2;
  format.options.insertSpaces = true;
  lsp::DocumentRangeFormattingParams formatRange;
  formatRange.textDocument = format.textDocument;
  formatRange.options = format.options;
  formatRange.range = range;
  once("formatting", services.formatter != nullptr, [&](std::size_t) {
    return services.formatter->formatDocument(document, format,
                                              cursiv::kNoCancel);
  });
  once("rangeFormatting", services.formatter != nullptr, [&](std::size_t) {
    return services.formatter->formatDocumentRange(document, formatRange,
                                                   cursiv::kNoCancel);
  });
  const auto onType = services.formatter != nullptr
                          ? services.formatter->formatOnTypeOptions()
                          : std::nullopt;
  lsp::DocumentOnTypeFormattingParams typeFormat;
  typeFormat.textDocument = format.textDocument;
  typeFormat.options = format.options;
  typeFormat.position = carets.back();
  if (onType) typeFormat.ch = onType->firstTriggerCharacter;
  once("onTypeFormatting", onType.has_value(), [&](std::size_t) {
    return services.formatter->formatDocumentOnType(document, typeFormat,
                                                    cursiv::kNoCancel);
  });
  std::vector<lsp::CompletionParams> completions(n);
  for (std::size_t i = 0; i < n; ++i) {
    completions[i].textDocument = format.textDocument;
    completions[i].position = carets[i];
  }
  sweep("completion", services.completionProvider != nullptr,
        [&](std::size_t i) {
          return services.completionProvider->getCompletion(
              document, completions[i], cursiv::kNoCancel);
        });
  sweep("hover", services.hoverProvider != nullptr, [&](std::size_t i) {
    return services.hoverProvider->getHoverContent(document, carets[i],
                                                   cursiv::kNoCancel);
  });
  sweep("definition", services.definitionProvider != nullptr,
        [&](std::size_t i) {
          return services.definitionProvider->getDefinition(document, carets[i],
                                                            cursiv::kNoCancel);
        });
  sweep("declaration", services.declarationProvider != nullptr,
        [&](std::size_t i) {
          return services.declarationProvider->getDeclaration(
              document, carets[i], cursiv::kNoCancel);
        });
  sweep("implementation", services.implementationProvider != nullptr,
        [&](std::size_t i) {
          return services.implementationProvider->getImplementation(
              document, carets[i], cursiv::kNoCancel);
        });
  sweep("typeDefinition", services.typeDefinitionProvider != nullptr,
        [&](std::size_t i) {
          return services.typeDefinitionProvider->getTypeDefinition(
              document, carets[i], cursiv::kNoCancel);
        });
  sweep("references", services.referencesProvider != nullptr,
        [&](std::size_t i) {
          return services.referencesProvider->findReferences(
              document, carets[i], true, cursiv::kNoCancel);
        });
  sweep("documentHighlight", services.documentHighlightProvider != nullptr,
        [&](std::size_t i) {
          return services.documentHighlightProvider->getDocumentHighlight(
              document, carets[i], cursiv::kNoCancel);
        });
  sweep("prepareRename", services.renameProvider != nullptr,
        [&](std::size_t i) {
          return services.renameProvider->prepareRename(document, carets[i],
                                                        cursiv::kNoCancel);
        });
  // Some languages refuse the name, which is measured as well.
  sweep("rename", services.renameProvider != nullptr,
        [&](std::size_t i) -> std::optional<lsp::WorkspaceEdit> {
          try {
            return services.renameProvider->rename(
                document, carets[i], "benchRenamed", cursiv::kNoCancel);
          } catch (const RequestError&) {
            return std::nullopt;
          }
        });
  lsp::SignatureHelpParams signature;
  signature.textDocument.uri = document.uri;
  sweep("signatureHelp", services.signatureHelpProvider != nullptr,
        [&](std::size_t i) {
          signature.position = carets[i];
          return services.signatureHelpProvider->provideSignatureHelp(
              document, signature, cursiv::kNoCancel);
        });
  once("inlayHint", services.inlayHintProvider != nullptr, [&](std::size_t) {
    return services.inlayHintProvider->getInlayHints(document, range,
                                                     cursiv::kNoCancel);
  });
  once("codeLens", services.codeLensProvider != nullptr, [&](std::size_t) {
    return services.codeLensProvider->provideCodeLens(document,
                                                      cursiv::kNoCancel);
  });
  once("documentLink", services.documentLinkProvider != nullptr,
       [&](std::size_t) {
         return services.documentLinkProvider->getDocumentLinks(
             document, cursiv::kNoCancel);
       });
  lsp::CodeActionParams actions;
  actions.textDocument.uri = document.uri;
  actions.range = Range{Position{0, 0}, carets.back()};
  for (const Diagnostic& diagnostic : document.diagnostics)
    actions.context.diagnostics.push_back(
        toLsp(diagnostic, document, *shared.documents));
  once("codeAction", services.codeActionProvider != nullptr, [&](std::size_t) {
    return services.codeActionProvider->getCodeActions(document, actions,
                                                       cursiv::kNoCancel);
  });
  sweep("prepareCallHierarchy", services.callHierarchyProvider != nullptr,
        [&](std::size_t i) {
          return services.callHierarchyProvider->prepareCallHierarchy(
              document, carets[i], cursiv::kNoCancel);
        });
  sweep("prepareTypeHierarchy", services.typeHierarchyProvider != nullptr,
        [&](std::size_t i) {
          return services.typeHierarchyProvider->prepareTypeHierarchy(
              document, carets[i], cursiv::kNoCancel);
        });
}

}  // namespace cursiv::bench::detail
