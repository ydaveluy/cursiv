// Many divisors, deep calls, a small stack and a bounded evaluation: what the
// calculator's own checks and interpreter must withstand. See
// `grammar_test.cpp` for the tests of the language itself.

#include <algorithm>
#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#if defined(__linux__)
#include <pthread.h>
#endif

#include "arithmetics/CoreServices.hpp"
#include "arithmetics/Interpreter.hpp"
#include "cursiv/Check.hpp"
#include "cursiv/ExpectDiagnosticOptions.hpp"
#include "cursiv/ValidationHelper.hpp"
#include "cursiv/ValidationResult.hpp"
#include "cursiv/services/CoreLanguage.hpp"
#include "cursiv/validation/Diagnostic.hpp"
#include "cursiv/validation/DocumentValidator.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/DocumentBuilder.hpp"
#include "cursiv/workspace/Documents.hpp"
#include "cursiv/workspace/FileSystemProvider.hpp"
#include "cursiv/workspace/MemoryFileSystemProvider.hpp"

namespace {

namespace ct = cursiv::test;

using Services = arith::ArithmeticsCoreServices;
using Shared = arith::ArithmeticsSharedCoreServices;

auto language(std::unique_ptr<cursiv::FileSystemProvider> files = nullptr) {
  return cursiv::createLanguage<Services, Shared, arith::install_core_module>(
      std::move(files));
}

void divisors_follow_edits_to_a_shared_definition() {
  auto disk = std::make_unique<cursiv::MemoryFileSystemProvider>();
  auto& files = *disk;
  const auto services = language(std::move(disk));
  constexpr std::string_view definitions = "file:///values.calc";
  constexpr std::string_view uses = "file:///uses.calc";
  std::string text = "module uses\n";
  for (int i = 0; i < 1024; ++i) text += "1 / f(1); 1 % f(2);\n";
  files.addFile(uses, std::move(text));
  files.addFile(definitions, "module values def z: 1; def f(x): x - z;");
  auto& builder = *services.shared->documentBuilder;
  const std::string_view both[]{definitions, uses};
  builder.update(both, {}, cursiv::kNoCancel);
  const auto document = services.shared->documents->getDocument(uses);
  CHECK(document != nullptr);
  if (!document) return;
  constexpr std::string_view kDivByZero = "Division by zero is detected.";
  CHECK(std::ranges::count(document->diagnostics, kDivByZero,
                           &cursiv::Diagnostic::message)
        == 1024);
  files.addFile(definitions, "module values def z: 3; def f(x): x - z;");
  builder.update({&definitions, 1}, {}, cursiv::kNoCancel);
  CHECK(document->diagnostics.empty());
}

// Every level adds a sum and two calls. The second call reuses the first
// result within a run, but a bounded run starts with no known constants.
void a_shared_constant_is_computed_once() {
  const auto arithmetics = language();
  std::string text = "module m\ndef d0: 1;\n";
  constexpr int kLevels = 64;
  for (int i = 1; i <= kLevels; ++i)
    text += "def d" + std::to_string(i) + ": d" + std::to_string(i - 1) + " + d"
            + std::to_string(i - 1) + ";\n";
  text += "d" + std::to_string(kLevels) + ";\n";
  const ct::ValidationResult said =
      ct::validationHelper(arithmetics.language, text);
  ct::expectNoIssues(said);
  const auto& module =
      static_cast<const arith::ast::Module&>(*said.document->parseResult.value);
  const auto& interpreter = *arithmetics.language.interpreter;
  const auto results = interpreter.evaluateModule(module);
  CHECK(results.size() == 1);
  if (results.size() != 1) return;
  const auto& [evaluation, value] = *results.begin();
  CHECK(value == 18446744073709551616.0);

  constexpr std::size_t kSteps = 2 + 3 * kLevels;
  const auto& expression = *evaluation->expression;
  CHECK(interpreter.evaluate(expression, kSteps) == value);
  CHECK(!interpreter.evaluate(expression, kSteps - 1));
  CHECK(interpreter.evaluate(expression, kSteps) == value);
}

// Calls keep their arguments below the body's operands, including sibling
// calls made while an outer binary expression already has a value waiting.
void calls_keep_parameters_and_pending_operands() {
  const auto arithmetics = language();
  const ct::ValidationResult said = ct::validationHelper(
      arithmetics.language,
      "module m\n"
      "def id(x): x;\n"
      "def pack(a, b): a * 10 + b;\n"
      "def body(x, y): pack(y, id(x)) + x + pack(id(y), x);\n"
      "def z: 5;\n"
      "def wrap(x): z + pack(x, id(z));\n"
      "def bad(x): 1 / (x - x);\n"
      "def wide(a,b,c,d,e,f,g,h,i,j): j - a;\n"
      "body(2, 3);\n"
      "pack(id(2), id(3));\n"
      "id(id(4));\n"
      "10 + body(2, 3) * 2;\n"
      "wrap(4);\n"
      "body(2, 3) / (1 - 1);\n"
      "pack(bad(1), id(9));\n"
      "1 + z * 2;\n"
      "body(7, 8);\n"
      "wide(1,2,3,4,5,6,7,8,9,10);\n");
  const auto* const module = cursiv::ast_cast<const arith::ast::Module>(
      said.document->parseResult.value);
  CHECK(module != nullptr);
  if (module == nullptr) return;
  const auto& interpreter = *arithmetics.language.interpreter;
  std::vector<std::optional<double>> values;
  const arith::ast::Expression* first = nullptr;
  for (const auto& [evaluation, value] : interpreter.evaluateModule(*module)) {
    CHECK(evaluation->expression != nullptr);
    if (evaluation->expression == nullptr) return;
    if (first == nullptr) first = evaluation->expression;
    CHECK(interpreter.evaluate(*evaluation->expression) == value);
    values.push_back(value);
  }
  CHECK((values
         == std::vector<std::optional<double>>{66.0, 23.0, 4.0, 142.0, 50.0,
                                               std::nullopt, std::nullopt, 11.0,
                                               181.0, 9.0}));
  CHECK(first != nullptr);
  if (first != nullptr) {
    CHECK(!interpreter.evaluate(*first, 1).has_value());
    CHECK(interpreter.evaluate(*first, 512) == 66.0);
    // A question stopped at any step leaves no state behind for the next.
    for (std::size_t budget = 1; budget < 64; ++budget) {
      const std::optional<double> bounded =
          interpreter.evaluate(*first, budget);
      CHECK(!bounded.has_value() || *bounded == 66.0);
      CHECK(interpreter.evaluate(*first) == 66.0);
    }
  }
}

#if defined(__linux__)
// A worker's stack can be small -- half a mebibyte on macOS, one on WASI -- so
// no walk holds a native frame per term or per call.
#ifdef NDEBUG
constexpr std::size_t kSmallStack = 64 * 1024;
#else
constexpr std::size_t kSmallStack = 256 * 1024;
#endif

struct Walk {
  const Services* services = nullptr;
  const cursiv::Document* document = nullptr;
  std::size_t said = 0;
  arith::EvaluationResult results;
};

void* walk(void* arg) {
  auto* job = static_cast<Walk*>(arg);
  job->said = job->services->documentValidator
                  ->validateDocument(*job->document, cursiv::kNoCancel)
                  .size();
  const auto& module =
      static_cast<const arith::ast::Module&>(*job->document->parseResult.value);
  job->results = job->services->interpreter->evaluateModule(module);
  return nullptr;
}

// A sum of many terms is as deep a tree as it has terms, and a chain of
// definitions is as deep a call stack as it has definitions.
void a_deep_module_fits_a_small_stack() {
  constexpr std::size_t kTerms = 20000;
  constexpr std::size_t kLevels = 5000;
  std::string text = "module m\ndef sum: x";
  for (std::size_t i = 0; i < kTerms; ++i) text += " + 1";
  text += ";\ndef x: 0;\ndef d0: 0;\n";
  for (std::size_t i = 1; i <= kLevels; ++i)
    text +=
        "def d" + std::to_string(i) + ": d" + std::to_string(i - 1) + " + 1;\n";
  text += "sum;\nd" + std::to_string(kLevels) + ";\n";

  const auto arithmetics = language();
  const ct::ValidationResult said =
      ct::validationHelper(arithmetics.language, text);
  ct::expectNoIssues(said);

  Walk job;
  job.services = &arithmetics.language;
  job.document = said.document.get();
  pthread_attr_t attr;
  pthread_attr_init(&attr);
  pthread_attr_setstacksize(&attr, kSmallStack);
  pthread_t th;
  const bool started = pthread_create(&th, &attr, &walk, &job) == 0;
  pthread_attr_destroy(&attr);
  CHECK(started);
  if (!started) return;
  pthread_join(th, nullptr);
  CHECK(job.said == 0);
  std::vector<double> values;
  for (const auto& [evaluation, value] : job.results)
    values.push_back(value.value_or(-1.0));
  CHECK(values
        == std::vector<double>{static_cast<double>(kTerms),
                               static_cast<double>(kLevels)});
}
#endif

}  // namespace

int main() {
  cursiv::test::countExpectations();
  divisors_follow_edits_to_a_shared_definition();
  a_shared_constant_is_computed_once();
  calls_keep_parameters_and_pending_operands();
#if defined(__linux__)
  a_deep_module_fits_a_small_stack();
#endif
  return cursiv::test::report("arithmetics_robustness_test");
}
