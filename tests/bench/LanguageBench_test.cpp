// The harness's own sums: the counters a hybrid CPU splits, a service's
// samples, and the rows of a language whose parser keeps no reference.
#include "cursiv/LanguageBench.hpp"

#include <array>
#include <memory>
#include <string_view>
#include <utility>

#include "cursiv/Check.hpp"
#include "cursiv/parser/Parser.hpp"
#include "cursiv/validation/DefaultValidationRegistry.hpp"
#include "workspace/lsp/LspModule.hpp"

using namespace cursiv::bench;

namespace {

PerfReading reading(std::uint64_t enabled, std::uint64_t running,
                    std::uint64_t instructions) {
  PerfReading r;
  r.enabled = enabled;
  r.running = running;
  r.instructions = instructions;
  r.cycles = instructions * 2;
  r.branchMisses = instructions / 10;
  r.cacheMisses = instructions / 20;
  r.valid = true;
  return r;
}

PerfSample hybrid(PerfReading core, PerfReading atom) {
  PerfSample s;
  s.valid = true;
  s.pmuCount = 2;
  s.pmu = {core, atom};
  return s;
}

// A workspace of one document, not built yet.
struct Unbuilt {
  Unbuilt() {
    cursiv::installDefaultSharedLspServices(shared);
    shared.serviceRegistry->registerServices(ws::create_lsp_services(shared));
    document = detail::unparsed_input(
        shared.serviceRegistry->getServices("file:///a.ws"), "file:///a.ws",
        "datatype A\n");
    shared.documents->addDocument(document);
  }
  void build() {
    cursiv::Document* const all[] = {document.get()};
    shared.documentBuilder->build(all, cursiv::kNoCancel);
  }
  ws::WorkspaceSharedServices shared;
  std::shared_ptr<cursiv::Document> document;
};

void clock_samples_only_stage_boundaries() {
  using enum cursiv::DocumentState;
  Unbuilt workspace;
  detail::PhaseClock clock;
  clock.listen(*workspace.shared.documentBuilder, false);
  clock.start();
  workspace.build();
  for (auto state : {Changed, Parsed, Linked}) CHECK(!clock.reached(state));
  for (auto state :
       {IndexedContent, ComputedScopes, IndexedReferences, Validated})
    CHECK(clock.reached(state));
}

// Parsing and indexing end with the document, not when the phase that also
// computes its scopes drains.
void the_first_stages_end_with_the_document() {
  using enum cursiv::DocumentState;
  Unbuilt workspace;
  detail::PhaseClock clock;
  clock.listen(*workspace.shared.documentBuilder, true);
  double indexed = 0;
  const auto listening = workspace.shared.documentBuilder->onDocumentPhase(
      IndexedContent,
      [&](const cursiv::Document&, const cursiv::CancellationToken&) {
        CHECK(clock.reached(Parsed));
        indexed = clock.span(IndexedContent);
      });
  clock.start();
  workspace.build();
  CHECK(indexed > 0);
  CHECK(clock.span(IndexedContent) == indexed);
}

void hybrid_coverage() {
  const PerfSample start = hybrid(reading(0, 0, 0), reading(0, 0, 0));
  // Running entirely on either CPU type must not look like 50% PMU coverage.
  for (const bool onAtom : {false, true}) {
    const auto end = onAtom
                         ? hybrid(reading(100, 0, 0), reading(100, 100, 100))
                         : hybrid(reading(100, 100, 100), reading(100, 0, 0));
    const PerfSample delta = perfDelta(start, end);
    CHECK(delta.valid);
    CHECK(!delta.scaled);
    CHECK(delta.instructions == 100);
    CHECK(delta.cycles == 200);
  }

  // A migration counts both portions once, without extrapolating each PMU
  // independently to the entire thread interval.
  const PerfSample migrated =
      perfDelta(start, hybrid(reading(100, 40, 40), reading(100, 60, 60)));
  CHECK(migrated.valid);
  CHECK(!migrated.scaled);
  CHECK(migrated.instructions == 100);
  CHECK(migrated.cycles == 200);
  CHECK(migrated.branchMisses == 10);
  CHECK(migrated.cacheMisses == 5);

  // Multiplexing still needs correction, using combined running coverage.
  const PerfSample contended =
      perfDelta(start, hybrid(reading(100, 20, 20), reading(100, 30, 30)));
  CHECK(contended.valid);
  CHECK(contended.scaled);
  CHECK(contended.instructions == 100);
  CHECK(contended.cycles == 200);

  const PerfSample unscheduled =
      perfDelta(start, hybrid(reading(100, 0, 0), reading(100, 0, 0)));
  CHECK(!unscheduled.valid);
}

void cumulative_intervals() {
  const PerfSample start =
      hybrid(reading(1000, 400, 400), reading(1000, 600, 600));
  const PerfSample end =
      hybrid(reading(1100, 440, 440), reading(1100, 660, 660));
  const PerfSample delta = perfDelta(start, end);
  CHECK(delta.valid);
  CHECK(!delta.scaled);
  CHECK(delta.instructions == 100);
  CHECK(delta.running == 100);
  CHECK(delta.enabled == 100);

  // A missing read or a reset between snapshots is not a zero-cost region.
  auto missing = end;
  missing.pmu[1].valid = false;
  CHECK(!perfDelta(start, missing).valid);
  CHECK(!perfDelta(end, start).valid);

  PerfSample genericStart, genericEnd;
  static_cast<PerfReading&>(genericStart) = reading(100, 100, 100);
  static_cast<PerfReading&>(genericEnd) = reading(200, 150, 150);
  const PerfSample generic = perfDelta(genericStart, genericEnd);
  CHECK(generic.valid);
  CHECK(generic.scaled);
  CHECK(generic.instructions == 100);
}

void keep_valid_repetition() {
  detail::Row row;
  std::array<PerfSample, detail::kStageCount> first{};
  for (std::size_t stage = 0; stage < detail::kStageCount; ++stage)
    static_cast<PerfReading&>(first[stage]) = reading(100, 100, 100 + stage);
  row.record_perf(10.0, first);

  std::array<PerfSample, detail::kStageCount> absent{};
  row.record_perf(5.0, absent);
  CHECK(row.perfBuildMs == 10.0);
  CHECK(row.perf[detail::kBuild].valid);
  CHECK(row.perf[detail::kBuild].instructions ==
        first[detail::kBuild].instructions);

  auto next = first;
  for (auto& sample : next) sample.instructions += 200;
  row.record_perf(12.0, next);
  CHECK(row.perfBuildMs == 10.0);
  CHECK(row.perf[detail::kBuild].instructions ==
        first[detail::kBuild].instructions);

  row.record_perf(8.0, next);
  CHECK(row.perfBuildMs == 8.0);
  for (std::size_t stage = 0; stage < detail::kStageCount; ++stage)
    CHECK(row.perf[stage].instructions == next[stage].instructions);
}

void every_sample_counts() {
  detail::ServiceMeasurement single;
  CHECK(single.samples == 0);
  CHECK(single.min == detail::kAbsent);
  CHECK(single.ms == detail::kAbsent);
  CHECK(single.worst == detail::kAbsent);

  single.record(9.0);
  CHECK(single.samples == 1);
  CHECK(single.min == 9.0);
  CHECK(single.ms == 9.0);
  CHECK(single.worst == 9.0);

  // Include every repetition of every probe, even slower calls and zeroes.
  detail::ServiceMeasurement sweep;
  for (const double elapsed : {3.0, 9.0, 6.0, 30.0, 12.0, 24.0})
    sweep.record(elapsed);
  CHECK(sweep.samples == 6);
  CHECK(sweep.min == 3.0);
  CHECK(sweep.ms == 14.0);
  CHECK(sweep.worst == 30.0);
  sweep.record(0.0);
  CHECK(sweep.samples == 7);
  CHECK(sweep.min == 0.0);
  CHECK(sweep.ms == 12.0);
  CHECK(sweep.worst == 30.0);
}

class WithoutReferences final : public cursiv::Parser {
 public:
  explicit WithoutReferences(std::unique_ptr<const cursiv::Parser> parser)
      : parser_(std::move(parser)) {}

  const cursiv::Grammar& getGrammar() const noexcept override {
    return parser_->getGrammar();
  }

  cursiv::ParseResult parse(
      std::string_view text,
      const cursiv::CancellationToken& cancel) const override {
    auto result = parser_->parse(text, cancel);
    CHECK(result.references && result.references->handles.empty());
    result.references.reset();
    return result;
  }

 private:
  std::unique_ptr<const cursiv::Parser> parser_;
};

void register_language(cursiv::SharedCoreServices& shared) {
  auto services = ws::create_lsp_services(
      dynamic_cast<ws::WorkspaceSharedServices&>(shared));
  services->parser =
      std::make_unique<WithoutReferences>(std::move(services->parser));
  shared.serviceRegistry->registerServices(std::move(services));
}

void a_parser_without_references_counts_none() {
  {
    cursiv::bench::detail::Row row;
    row.references = row.resolved = 99;
    const cursiv::bench::detail::Source source{
        "/* header */ datatype lowercase // end", ".ws"};
    cursiv::bench::detail::ws_stages<ws::WorkspaceSharedServices>(
        2, false, {}, 0, "workspace", {&source, 1}, row, register_language);
    CHECK(row.tokens == 2);
    CHECK(row.nodes == 2);
    CHECK(row.references == 0);
    CHECK(row.resolved == 0);
    CHECK(row.diagnostics == 1);
    CHECK(row.ms[cursiv::bench::detail::kParse] >= 0);
  }
  {
    cursiv::bench::detail::MultiRow row;
    row.references = row.resolved = 99;
    const cursiv::bench::detail::Source files[] = {
        {"datatype Text", ".ws"}, {"datatype lowercase", ".ws"}};
    cursiv::bench::detail::multi_stages<ws::WorkspaceSharedServices>(
        2, {}, "workspace", files, {0}, row, register_language);
    CHECK(row.tokens == 4);
    CHECK(row.nodes == 4);
    CHECK(row.references == 0);
    CHECK(row.resolved == 0);
    CHECK(row.diagnostics == 1);
    CHECK(row.points.size() == 1);
  }
}

// A language whose validation is document hooks alone still has its validation
// timed, though it reports nothing.
void register_hooked_language(cursiv::SharedCoreServices& shared) {
  auto services = ws::create_lsp_services(
      dynamic_cast<ws::WorkspaceSharedServices&>(shared));
  services->validationRegistry =
      std::make_unique<cursiv::DefaultValidationRegistry>(*services);
  services->validationRegistry->registerBeforeDocument(
      [](const cursiv::Document&, cursiv::ValidationAcceptor&,
         const cursiv::CancellationToken&) {});
  shared.serviceRegistry->registerServices(std::move(services));
}

void document_hooks_are_a_validation() {
  cursiv::bench::detail::Row row;
  const cursiv::bench::detail::Source source{"datatype Text", ".ws"};
  cursiv::bench::detail::ws_stages<ws::WorkspaceSharedServices>(
      1, false, {}, 0, "workspace", {&source, 1}, row,
      register_hooked_language);
  CHECK(row.diagnostics == 0);
  CHECK(row.ms[cursiv::bench::detail::kValidate] !=
        cursiv::bench::detail::kAbsent);
}

// A run that cannot go on returns its status for `main` to return: exiting
// from inside would leave its services' workers running into the process
// teardown, which Windows does not always survive.
void a_failed_run_returns_its_status() {
  char program[] = "LanguageBench_test";
  char missing[] = "LanguageBench_test-missing.ws";
  char unknown[] = "--unknown";
  char* readsNothing[] = {program, missing, nullptr};
  char* misspelt[] = {program, unknown, nullptr};
  CHECK((runLanguage<ws::WorkspaceSharedServices, register_language>(
             2, readsNothing) == 1));
  CHECK((runLanguage<ws::WorkspaceSharedServices, register_language>(
             2, misspelt) == 2));
}

void an_option_refuses_what_is_not_a_number() {
  const auto status = [](std::string option, std::string value) {
    std::string program = "LanguageBench_test";
    std::string list = "--list";
    char* arguments[] = {program.data(), list.data(), option.data(),
                         value.data(), nullptr};
    return runLanguage<ws::WorkspaceSharedServices, register_language>(
        4, arguments);
  };
  for (const char* const option : {"--sizes", "--iterations", "--multi-bytes",
                                   "--workers", "--single-workers", "--pause"})
    for (const char* const value : {"x", "16Q", "16K1", "-1", "99999999999G"})
      CHECK(status(option, value) == 2);
  for (const char* const value : {"16", "16K", "1m"})
    CHECK(status("--sizes", value) == 0);
}

}  // namespace

int main() {
  clock_samples_only_stage_boundaries();
  the_first_stages_end_with_the_document();
  hybrid_coverage();
  cumulative_intervals();
  keep_valid_repetition();
  every_sample_counts();
  a_parser_without_references_counts_none();
  document_hooks_are_a_validation();
  a_failed_run_returns_its_status();
  an_option_refuses_what_is_not_a_number();
  return cursiv::test::report("LanguageBench_test");
}
