#include "arithmetics/Evaluator.hpp"

#include <ostream>

#include "arithmetics/CoreServices.hpp"
#include "arithmetics/Interpreter.hpp"
#include "cursiv/cli.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/TextDocument.hpp"

namespace arith {

int eval_file(std::string_view path, cursiv::SharedCoreServices& shared,
              std::ostream& out, std::ostream& err) {
  return eval_document(cursiv::buildDocumentFromPath(path, shared), path, out,
                       err);
}

int eval_document(const cursiv::Document& document, std::string_view path,
                  std::ostream& out, std::ostream& err) {
  if (cursiv::hasErrorDiagnostics(document)) {
    err << "There are validation errors:\n";
    cursiv::printDiagnostics(document, path, err);
    return cursiv::kDiagnostics;
  }

  const auto* services =
      dynamic_cast<const ArithmeticsCoreServices*>(document.language);
  const auto* module =
      cursiv::ast_cast<ast::Module>(document.parseResult.value);
  if (!services || !module) {
    err << "Unable to evaluate invalid arithmetics module.\n";
    return cursiv::kDiagnostics;
  }

  const cursiv::TextDocument& text = document.textDocument();
  bool failed = false;
  for (const auto& [evaluation, value] :
       services->interpreter->evaluateModule(*module)) {
    if (!evaluation->expression) continue;
    const cursiv::CstNode& span =
        document.parseResult.cst()[evaluation->expression->cstNodeId];
    const auto line = text.positionAt(span.begin, cursiv::kNoCancel).line + 1;
    const std::string_view source =
        text.getText().substr(span.begin, span.end - span.begin);
    // A valid module can still divide by a zero that a parameter brings: the
    // evaluation is reported, not dropped.
    if (!value) {
      failed = true;
      err << "line " << line << ": " << source << " cannot be evaluated\n";
      continue;
    }
    out << "line " << line << ": " << source << " ===> " << number_text(*value)
        << '\n';
  }
  return failed ? cursiv::kDiagnostics : cursiv::kClean;
}

}  // namespace arith
