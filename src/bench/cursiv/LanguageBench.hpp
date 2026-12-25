// Reusable language benchmarks: document builds and installed LSP providers.
#pragma once

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <ratio>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include "cursiv/PerfCounters.hpp"
#include "cursiv/Rss.hpp"
#include "cursiv/execution/TaskScheduler.hpp"
#include "cursiv/parser/Parser.hpp"
#include "cursiv/references/ScopeComputation.hpp"
#include "cursiv/services/CoreServices.hpp"
#include "cursiv/services/LanguageMetaData.hpp"
#include "cursiv/services/LspServices.hpp"
#include "cursiv/services/ServiceRegistry.hpp"
#include "cursiv/services/SharedCoreServices.hpp"
#include "cursiv/services/SharedLspServices.hpp"
#include "cursiv/syntax-tree/AstNode.hpp"
#include "cursiv/syntax-tree/Cst.hpp"
#include "cursiv/syntax-tree/CstLeaf.hpp"
#include "cursiv/syntax-tree/CstNode.hpp"
#include "cursiv/syntax-tree/CstUtils.hpp"
#include "cursiv/syntax-tree/DocumentReferences.hpp"
#include "cursiv/syntax-tree/ParseResult.hpp"
#include "cursiv/syntax-tree/ReferenceInfo.hpp"
#include "cursiv/validation/Diagnostic.hpp"
#include "cursiv/validation/ValidationRegistry.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/DocumentBuilder.hpp"
#include "cursiv/workspace/DocumentFactory.hpp"
#include "cursiv/workspace/Documents.hpp"
#include "cursiv/workspace/WorkspaceLock.hpp"

namespace cursiv::bench {

namespace detail {

// The stages of one cold build: `parse` until the last document is parsed,
// `index` until it is indexed, `scopes`, `link` up to `IndexedReferences`,
// `validate`. They tile `build`, and all come from the fastest build.
enum Stage : std::size_t {
  kParse,
  kIndex,
  kScopes,
  kLink,
  kValidate,
  kBuild,
  kStageCount,
};

// Why `validate` has no figure: with no check and no diagnostic, the phase
// does nothing.
inline constexpr const char* kValidateAbsentWhy =
    "this language registers no validation check and publishes no "
    "diagnostic -- the phase has nothing to do";

// A stage that did not run is negative, never zero: zero is a legitimate
// measurement at 16 KiB and would print as a stage that took no time.
inline constexpr double kAbsent = -1.0;

struct ServiceMeasurement {
  std::string name;
  double min = kAbsent;
  double ms = kAbsent;     // mean of all timed calls, excluding warmups
  double worst = kAbsent;  // maximum of all timed calls
  std::size_t samples = 0;
  std::size_t results = 0;  // items returned over one pass
  std::size_t probes = 0;

  void record(double elapsed) {
    if (samples == 0) {
      min = ms = worst = elapsed;
      samples = 1;
      return;
    }
    min = std::min(min, elapsed);
    worst = std::max(worst, elapsed);
    ms += (elapsed - ms) / static_cast<double>(++samples);
  }
};

inline bool is_token(const CstLeaf& leaf) {
  return !leaf.hidden && leaf.begin != leaf.end;
}

struct DocumentCounts {
  std::size_t tokens = 0;
  std::size_t nodes = 0;
  std::size_t references = 0;
  std::size_t resolved = 0;
  std::size_t diagnostics = 0;

  void add_tree(const ParseResult& result);
  void count_documents(std::span<Document* const> documents);
};

// A text and the extension it is opened under.
struct Source {
  std::string text;
  const char* extension;
};

struct Row : DocumentCounts {
  std::string language;
  std::string label;   // "16KiB", "128MiB"
  std::string source;  // "generated" | "disk:<path>"
  std::size_t bytes = 0;
  int iterations = 0;
  std::size_t singleWorkers = 0;
  bool recovery = false;
  // A pause before each timed build makes the stage times medians, not bests.
  std::chrono::milliseconds pause{};
  double ms[kStageCount] = {kAbsent, kAbsent, kAbsent,
                            kAbsent, kAbsent, kAbsent};
  // What the stage cost in hardware, all of it read off one build -- see
  // `ws_stages`. Hardware columns are hidden when counters are unavailable.
  PerfSample perf[kStageCount] = {};
  double perfBuildMs = kAbsent;

  // A faster repetition without PMU coverage must not erase valid counts.
  // Keep all phases from the fastest build with a measured total.
  void record_perf(double buildMs,
                   const std::array<PerfSample, kStageCount>& samples) {
    if (!samples[kBuild].valid || (perfBuildMs >= 0 && buildMs >= perfBuildMs))
      return;
    std::ranges::copy(samples, perf);
    perfBuildMs = buildMs;
  }

  // ...and what it made resident: the stage figure is what the phase asked
  // the OS for, the peak is the build's own ceiling. Comparable for one
  // language across binaries, never between languages of one run.
  RssSample rss[kStageCount] = {};
  // Whether the high-water mark was brought down before that build: where it
  // was not, the peak is the whole process's.
  bool rssPeakReset = false;
  std::vector<ServiceMeasurement> lsp;
};

// One workspace, N documents, one `build` over them all. Every shape cuts the
// same byte budget, so the rows compare.
enum class Shape : std::size_t { ManySmall, Medium, FewLarge, Mixed, Count };

}  // namespace detail

// How the reference graph of a shape's corpus is wired. Both regimes drive
// the link phase for real -- an intra-document reference through local
// scopes is still work -- but a curve averaging them would describe neither.
enum class Refs : std::uint8_t { Intra, Cross };

namespace detail {

// One point of a scaling curve.
struct MultiPoint {
  std::size_t workers = 0;
  double totalMs = 0.0;  // the whole build, from Changed
  double linkMs =
      0.0;  // everything after phase 1: IndexedContent -> Validated drain
};

struct MultiRow : DocumentCounts {
  std::string language;
  std::string shape;
  Refs refs = Refs::Intra;
  std::size_t files = 0;
  std::size_t bytes = 0;
  int iterations = 0;
  // A pause before each timed build makes the points medians, not bests.
  std::chrono::milliseconds pause{};
  std::vector<MultiPoint> points;
};

struct Options {
  std::vector<std::size_t> sizes;
  int iterations = 0;  // 0 -> a default that shrinks as the size grows
  std::string filter;
  std::string jsonPath;
  std::string csvPath;
  std::string dumpDir;
  std::string corpusDir;
  std::vector<std::string> files;
  bool help = false;
  bool lsp = true;
  bool recovery = false;
  bool full = false;
  bool list = false;
  // The multi-document lane. It runs by default; `--no-multi` skips it and
  // `--multi` runs it alone.
  bool multi = true;
  bool stages = true;
  std::size_t multiBytes = 0;  // 0 -> kDefaultMultiBytes / kFullMultiBytes
  std::vector<std::size_t> workers;
  // Workers for single-document builds and LSP requests.
  std::size_t singleWorkers = 0;
  // One language, one cold build, read for resident bytes alone: a warm
  // allocator would hide what the build needs.
  bool rss = false;
  // The idle time before each timed build: the latency of one edit, once the
  // cores have slowed down.
  std::chrono::milliseconds pause{};
  // The filter matches a whole name, not a prefix: `--rss` sets it once it
  // has chosen its language.
  bool exact = false;
};

inline constexpr std::size_t kDefaultMultiBytes = std::size_t{16} << 20;
inline constexpr std::size_t kFullMultiBytes = std::size_t{64} << 20;

inline bool selected(const Options& o, std::string_view name) {
  if (o.exact) return name == o.filter;
  return o.filter.empty() || name.find(o.filter) != std::string_view::npos;
}

inline double ms_since(std::chrono::steady_clock::time_point t0) {
  return std::chrono::duration<double, std::milli>(
             std::chrono::steady_clock::now() - t0)
      .count();
}

// A run that cannot go on, thrown to its entry point with the status to end
// on, so the services built so far stop their threads first.
struct Stop {
  int status;
};

[[noreturn]] inline void refused(const char* name, const char* what) {
  std::fprintf(stderr, "[bench] %s: the corpus was %s -- no figure\n", name,
               what);
  throw Stop{1};
}

// A string from the command line, the environment or the disk, made safe to
// print: control characters are escaped, so no input forges a line.
inline std::string printable(std::string_view text) {
  constexpr char kHex[] = "0123456789abcdef";
  std::string out;
  out.reserve(text.size());
  for (const char c : text) {
    const auto byte = static_cast<unsigned char>(c);
    if (byte >= 0x20 && byte != 0x7f) {
      out += c;
      continue;
    }
    out += "\\x";
    out += kHex[byte >> 4];
    out += kHex[byte & 0xf];
  }
  return out;
}

// Every file the bench opens: the resolved path must name a regular file, a
// directory or nothing yet. A path that does not resolve is opened as given.
inline std::filesystem::path checked_path(const std::string& path) {
  std::error_code ec;
  std::filesystem::path resolved = std::filesystem::weakly_canonical(path, ec);
  if (ec) resolved = path;
  if (const std::filesystem::file_status status =
          std::filesystem::status(resolved, ec);
      std::filesystem::exists(status) &&
      !std::filesystem::is_regular_file(status) &&
      !std::filesystem::is_directory(status)) {
    std::fprintf(stderr,
                 "language_bench: refusing '%s': not a regular file or a "
                 "directory\n",
                 printable(path).c_str());
    throw Stop{1};
  }
  return resolved;
}

}  // namespace detail

// A descriptor for one language, used by single-language executables and
// by the example driver. All callbacks use the language server registration.
struct Language {
  const char* name;
  const char* languageId;
  const char* extension;
  std::string (*corpus)(std::size_t bytes);
  void (*parse)(const std::string& src);
  // The first source is the measured document, built with the ones after it.
  void (*workspace)(int iterations, bool resident,
                    std::chrono::milliseconds pause, std::size_t workers,
                    std::span<const detail::Source> sources, detail::Row&);

  // Null on both when the language has no per-file generator: a workspace of N
  // copies of the same single-document corpus is N duplicate symbol sets, and
  // that is not a workspace.
  std::string (*multiFile)(std::size_t fileIndex, std::size_t bytes);
  void (*multi)(int iterations, std::chrono::milliseconds pause,
                std::span<const detail::Source> files,
                const std::vector<std::size_t>& workers, detail::MultiRow&);
  Refs multiRefs;
  void (*lsp)(int iterations, const std::string& src, detail::Row&);
  // A document built beside each generated one under its own extension, such
  // as the tests that cover a requirements file. Null when there is none.
  std::string (*companion)(std::string_view text) = nullptr;
  const char* companionExtension = "";
};

// The same driver serves cursiv's examples and an embedded consumer. A null
// corpus callback means that the caller supplies files on the command line.
int run(int argc, char** argv, std::span<const Language> languages);

namespace detail {

// Check that the input parses without recovery before the timed build. The
// instruction-count mode repeats the parser API without timing workspace work.
void parse_probe(const char* name, const Parser& parser,
                 const std::string& src);

// Sample only the phases that end a measured stage. Intermediate reads
// would charge the cost of the probe to that stage.
class PhaseClock final {
 public:
  using Clock = std::chrono::steady_clock;

  // Samples the builds of `builder` for as long as the clock lives. A document
  // is parsed, indexed and scoped in one phase: only its own states, asked for
  // with `documents`, tell the three apart.
  void listen(cursiv::DocumentBuilder& builder, bool documents) {
    using enum cursiv::DocumentState;
    for (const cursiv::DocumentState state :
         {IndexedContent, ComputedScopes, IndexedReferences, Validated})
      _subscriptions.push_back(builder.onBuildPhase(
          state, [this, state](std::span<cursiv::Document* const>,
                               const cursiv::CancellationToken&) {
            if (state != IndexedContent || !reached(state)) sample(state);
          }));
    if (!documents) return;
    for (const cursiv::DocumentState state : {Parsed, IndexedContent})
      _subscriptions.push_back(builder.onDocumentPhase(
          state, [this, state](const cursiv::Document&,
                               const cursiv::CancellationToken&) {
            const std::scoped_lock lock(_mutex);
            sample(state);
          }));
  }

  void start(const PerfCounters* perf = nullptr,
             bool resident = false) noexcept {
    for (Clock::time_point& t : _at) t = Clock::time_point{};
    for (PerfSample& s : _sample) s = PerfSample{};
    for (RssSample& s : _rss) s = RssSample{};
    _perf = perf;
    _resident = resident;
    _startSample = perf != nullptr ? perf->read() : PerfSample{};
    _startRss = resident ? rss_now() : RssSample{};
    _start = Clock::now();
  }

  [[nodiscard]] bool reached(cursiv::DocumentState s) const noexcept {
    return _at[static_cast<std::size_t>(s)] != Clock::time_point{};
  }
  // The interval between two phases, in milliseconds; without `from`, from the
  // call that started the build.
  [[nodiscard]] double span(cursiv::DocumentState to) const {
    return ms_between(_start, _at[static_cast<std::size_t>(to)]);
  }
  [[nodiscard]] double span(cursiv::DocumentState from,
                            cursiv::DocumentState to) const {
    return ms_between(_at[static_cast<std::size_t>(from)],
                      _at[static_cast<std::size_t>(to)]);
  }
  // The same two windows, in hardware counts.
  [[nodiscard]] PerfSample counts(cursiv::DocumentState to) const {
    return perfDelta(_startSample, _sample[static_cast<std::size_t>(to)]);
  }
  [[nodiscard]] PerfSample counts(cursiv::DocumentState from,
                                  cursiv::DocumentState to) const {
    return perfDelta(_sample[static_cast<std::size_t>(from)],
                     _sample[static_cast<std::size_t>(to)]);
  }
  // ...and in resident bytes.
  [[nodiscard]] RssSample held(cursiv::DocumentState to) const {
    return rss_delta(_startRss, _rss[static_cast<std::size_t>(to)]);
  }
  [[nodiscard]] RssSample held(cursiv::DocumentState from,
                               cursiv::DocumentState to) const {
    return rss_delta(_rss[static_cast<std::size_t>(from)],
                     _rss[static_cast<std::size_t>(to)]);
  }

 private:
  void sample(cursiv::DocumentState reached) {
    const auto phase = static_cast<std::size_t>(reached);
    _at[phase] = Clock::now();
    if (_perf != nullptr) _sample[phase] = _perf->read();
    if (_resident) _rss[phase] = rss_now();
  }
  [[nodiscard]] static double ms_between(Clock::time_point a,
                                         Clock::time_point b) {
    return std::chrono::duration<double, std::milli>(b - a).count();
  }

  std::mutex _mutex;
  Clock::time_point _start{};
  std::array<Clock::time_point, cursiv::kDocumentStateCount> _at{};
  const PerfCounters* _perf = nullptr;
  bool _resident = false;
  PerfSample _startSample{};
  std::array<PerfSample, cursiv::kDocumentStateCount> _sample{};
  RssSample _startRss{};
  std::array<RssSample, cursiv::kDocumentStateCount> _rss{};
  std::vector<cursiv::Subscription> _subscriptions;
};

// Prepare bytes and routing outside the clock, leaving parsing to the measured
// build. The factory's fromString already parses and returns `Parsed`, so using
// it here would exclude parsing from both `parse` and `build`.
inline std::shared_ptr<cursiv::Document> unparsed_input(
    const cursiv::CoreServices& core, std::string uri,
    const std::string& text) {
  auto document =
      std::make_shared<cursiv::Document>(cursiv::TextDocument::create(
          std::move(uri), core.languageMetaData.languageId, 0, text));
  document->language = &core;
  // The supplied buffer is authoritative; no disk read belongs in this lane.
  document->isOpen = true;
  return document;
}

// `CURSIV_BENCH_DUMP=DIR`: what one build published, for an identity check
// across binaries -- every diagnostic whole, every edge with its target, every
// failed reference. Written off the clock, after the last repetition.
inline void dump_document(std::FILE* out, const cursiv::Document& d) {
  using namespace cursiv;
  std::fprintf(out, "doc %s\n", d.uri.c_str());
  for (const Diagnostic& g : d.diagnostics) {
    std::string code = "-";
    if (g.code && g.code->isString()) code = g.code->string();
    if (g.code && g.code->isInteger()) code = std::to_string(g.code->integer());
    const auto& payload = g.details.read().data;
    const std::string data = payload ? payload->toJsonString() : "-";
    std::fprintf(out, "diag %u %u %d %s %.*s | %s | %s\n", g.range.begin,
                 g.range.end, static_cast<int>(g.severity), code.c_str(),
                 static_cast<int>(g.source.size()), g.source.data(),
                 g.message.c_str(), data.c_str());
    for (const cursiv::detail::QuickFix& fix : g.details.read().quickFixes)
      std::fprintf(out, "fix %u %u %s | %s\n", fix.range.begin, fix.range.end,
                   fix.title.c_str(), fix.newText.c_str());
  }
  const DocumentReferences* const references = d.parseResult.references.get();
  if (references == nullptr) return;
  references->visitResolved(
      references->handles, cursiv::kNoCancel,
      [&](TextOffset begin, TextOffset end, const AstNode& target, bool multi) {
        const Document* const targetDocument = target.getDocument();
        const CstNode* const at =
            targetDocument != nullptr && target.cstNodeId != kNoNode
                ? &targetDocument->parseResult.cst()[target.cstNodeId]
                : nullptr;
        std::fprintf(
            out, "ref %u %u %d -> %s %.*s %u %u\n", begin, end, multi ? 1 : 0,
            targetDocument != nullptr ? targetDocument->uri.c_str() : "?",
            static_cast<int>(target.type->name.size()),
            target.type->name.data(), at != nullptr ? at->begin : 0,
            at != nullptr ? at->end : 0);
      });
  references->visitUnresolved(
      cursiv::kNoCancel, [&](LinkingErrorKind why, TextOffset begin,
                             TextOffset end, const ReferenceInfo& site) {
        std::fprintf(out, "unresolved %d %u %u %.*s\n", static_cast<int>(why),
                     begin, end, static_cast<int>(site.referenceText.size()),
                     site.referenceText.data());
      });
}

inline void dump_build(const std::string& name,
                       std::span<cursiv::Document* const> documents) {
  const char* const dir = std::getenv("CURSIV_BENCH_DUMP");
  if (dir == nullptr) return;
  const std::string path = std::string(dir) + "/" + name + ".txt";
  std::FILE* const out = std::fopen(checked_path(path).string().c_str(), "w");
  if (out == nullptr) refused(name.c_str(), "not dumped: the file won't open");
  for (const cursiv::Document* d : documents) dump_document(out, *d);
  const bool written = std::ferror(out) == 0;
  if (std::fclose(out) != 0 || !written)
    refused(name.c_str(), "not dumped: the file was not written whole");
}

// Returns once every worker has run a part: on a wasm host, a worker boots
// tens of milliseconds after the pool returns.
inline void warm_pool(cursiv::TaskScheduler& scheduler, std::size_t workers) {
  if (workers == 0) return;
  const cursiv::CancellationToken token;
  // Two items per thread, the submitting one included, so that every round
  // wakes the whole pool; a thread seen in any round has started.
  const std::vector range(std::max<std::size_t>(64, 2 * (workers + 1)), 0);
  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(2);
  std::mutex lock;
  std::set<std::thread::id> seen;
  for (;;) {
    scheduler.parallelFor(token, range, [&](int) {
      const auto until =
          std::chrono::steady_clock::now() + std::chrono::microseconds(500);
      while (std::chrono::steady_clock::now() < until) {
        // busy-wait: keep this worker occupied until `until`
      }
      const std::lock_guard guard(lock);
      seen.insert(std::this_thread::get_id());
    });
    if (seen.size() > workers || std::chrono::steady_clock::now() > deadline)
      return;
  }
}

// `resident` is `--rss`: one build, read for resident bytes alone. Otherwise
// untimed builds warm the pool for `kWarmup`, then each repetition is a
// counted build, when the PMU answers, then a timed one, after `pause`. The
// row keeps the fastest timed build, or the median one after a pause.
template <class Shared>
void ws_stages(
    int iterations, bool resident, std::chrono::milliseconds pause,
    std::size_t workers, const char* languageId,
    std::span<const Source> sources, Row& row,
    const std::function<void(cursiv::SharedCoreServices&)>& register_) {
  using namespace cursiv;
  enum class Probe : std::uint8_t { Clock, Counters, Resident, Warm };
  // A worker's first run of a stage faults in its own allocator pages, which a
  // server pays once.
  constexpr auto kWarmup = std::chrono::milliseconds(100);

  std::vector<std::array<double, kStageCount>> timings;
  bool validated = false;
  PerfCounters perf;
  const int builds = resident ? 1 : perf.active() ? 2 * iterations : iterations;
  // A document built alone uses the whole pool, as in a server, kept across
  // the row's builds. A counted build runs on this thread, which they read.
  auto pool = std::make_unique<TaskScheduler>(workers);
  warm_pool(*pool, workers);
  auto alone = std::make_unique<TaskScheduler>(0);

  const auto warmUntil = std::chrono::steady_clock::now() + kWarmup;
  for (int n = 0; n < builds;) {
    const Probe probe = resident ? Probe::Resident
                        : std::chrono::steady_clock::now() < warmUntil
                            ? Probe::Warm
                        : perf.active() && n % 2 == 0 ? Probe::Counters
                                                      : Probe::Clock;
    Shared shared;
    std::unique_ptr<TaskScheduler>& scheduler =
        probe == Probe::Counters ? alone : pool;
    shared.taskScheduler = std::move(scheduler);
    installDefaultSharedLspServices(shared);
    register_(shared);
    Documents& docs = *shared.documents;
    DocumentBuilder& builder = *shared.documentBuilder;
    std::vector<std::shared_ptr<Document>> held;
    std::vector<Document*> all;
    for (const Source& source : sources) {
      std::string uri = std::string("file:///bench/main") + source.extension;
      const CoreServices& services = shared.serviceRegistry->getServices(uri);
      held.push_back(unparsed_input(services, std::move(uri), source.text));
      docs.addDocument(held.back());
      all.push_back(held.back().get());
    }
    const Document& d = *held.front();
    const CoreServices& core = *d.language;
    // The main document is built last: on one thread, its states end the
    // stages.
    std::ranges::reverse(all);

    PhaseClock clock;
    clock.listen(*shared.documentBuilder, true);
    if (probe == Probe::Counters) {
      perf.reset();
      perf.enable();
    }
    // Brought down so the peak is this build's, not the process's.
    const bool peakReset = probe == Probe::Resident && rss_reset();
    if (probe == Probe::Clock) std::this_thread::sleep_for(pause);
    clock.start(probe == Probe::Counters ? &perf : nullptr,
                probe == Probe::Resident);
    builder.build(all, cursiv::kNoCancel);
    if (probe == Probe::Counters) perf.disable();
    for (const Document* document : all)
      if (document->state.load() != DocumentState::Validated)
        refused(languageId, "left below Validated by the builder");
    if (!clock.reached(DocumentState::Validated))
      refused(languageId, "the build drained no Validated phase");
    if (row.recovery) {
      if (!d.parseResult || !d.parseResult.cst().recovered())
        refused(languageId, "not repaired into a tree");
    } else if (std::ranges::any_of(all, [](const Document* document) {
                 return !document->parseResult.diagnostics.empty();
               }))
      refused(languageId, "refused by the parser inside the workspace");

    switch (probe) {
      case Probe::Counters:
        row.record_perf(
            clock.span(DocumentState::Validated),
            {clock.counts(DocumentState::Parsed),
             clock.counts(DocumentState::Parsed, DocumentState::IndexedContent),
             clock.counts(DocumentState::IndexedContent,
                          DocumentState::ComputedScopes),
             clock.counts(DocumentState::ComputedScopes,
                          DocumentState::IndexedReferences),
             clock.counts(DocumentState::IndexedReferences,
                          DocumentState::Validated),
             clock.counts(DocumentState::Validated)});
        break;
      case Probe::Resident:
        row.rss[kParse] = clock.held(DocumentState::Parsed);
        row.rss[kIndex] =
            clock.held(DocumentState::Parsed, DocumentState::IndexedContent);
        row.rss[kScopes] = clock.held(DocumentState::IndexedContent,
                                      DocumentState::ComputedScopes);
        row.rss[kLink] = clock.held(DocumentState::ComputedScopes,
                                    DocumentState::IndexedReferences);
        row.rss[kValidate] = clock.held(DocumentState::IndexedReferences,
                                        DocumentState::Validated);
        row.rss[kBuild] = clock.held(DocumentState::Validated);
        row.rssPeakReset = peakReset;
        break;
      case Probe::Clock: {
        // Every stage of one build, as `record_perf` keeps its counts.
        timings.push_back({});
        auto& stages = timings.back();
        stages[kBuild] = clock.span(DocumentState::Validated);
        stages[kParse] = clock.span(DocumentState::Parsed);
        stages[kIndex] =
            clock.span(DocumentState::Parsed, DocumentState::IndexedContent);
        stages[kScopes] = clock.span(DocumentState::IndexedContent,
                                     DocumentState::ComputedScopes);
        stages[kLink] = clock.span(DocumentState::ComputedScopes,
                                   DocumentState::IndexedReferences);
        stages[kValidate] = clock.span(DocumentState::IndexedReferences,
                                       DocumentState::Validated);
        // A language with no check, document hooks included, and nothing to
        // publish has no validation to time -- see `kValidateAbsentWhy`.
        const ValidationRegistry* registry = core.validationRegistry.get();
        validated =
            core.documentValidator != nullptr &&
            ((registry != nullptr && (registry->checkCount() != 0 ||
                                      !registry->checksBefore().empty() ||
                                      !registry->checksAfter().empty())) ||
             !d.diagnostics.empty());
        break;
      }
      case Probe::Warm:
        break;
    }

    if (probe != Probe::Warm && n + 1 == builds) {
      row.count_documents(all);
      dump_build(std::string(languageId) + "-" +
                     std::to_string(sources.front().text.size()),
                 all);
    }
    // Taken back before `shared` goes, for the row's next build.
    scheduler = std::move(shared.taskScheduler);
    if (probe != Probe::Warm) ++n;
  }

  if (timings.empty()) return;
  std::ranges::sort(timings, {},
                    [](const auto& stages) { return stages[kBuild]; });
  const auto& kept =
      pause.count() > 0 ? timings[timings.size() / 2] : timings.front();
  row.ms[kParse] = kept[kParse];
  row.ms[kIndex] = kept[kIndex];
  row.ms[kScopes] = kept[kScopes];
  // Zero references make the stage an empty loop whose throughput would read
  // as millions of MiB/s: absent, like `validate`.
  row.ms[kLink] = row.references == 0 ? kAbsent : kept[kLink];
  row.ms[kBuild] = kept[kBuild];
  row.ms[kValidate] = validated ? kept[kValidate] : kAbsent;
}

// N documents, one cold build per pool width, timed at the fastest of its
// repetitions, or the median one after `pause`: `total` from `Changed` to
// `Validated`, `link` from `IndexedContent` on. `register_` installs the checks
// the server runs.
template <class Shared>
void multi_stages(
    int iterations, std::chrono::milliseconds pause, const char* languageId,
    std::span<const Source> files, const std::vector<std::size_t>& workerPoints,
    MultiRow& row,
    const std::function<void(cursiv::SharedCoreServices&)>& register_) {
  using namespace cursiv;

  for (const std::size_t workers : workerPoints) {
    std::vector<MultiPoint> timings;
    for (int i = 0; i < iterations; ++i) {
      Shared shared;
      shared.taskScheduler = std::make_unique<TaskScheduler>(workers);
      warm_pool(*shared.taskScheduler, workers);
      installDefaultSharedLspServices(shared);
      register_(shared);

      Documents& docs = *shared.documents;
      DocumentBuilder& builder = *shared.documentBuilder;
      std::vector<std::shared_ptr<Document>> held;
      std::vector<Document*> all;
      held.reserve(files.size());
      all.reserve(files.size());
      for (std::size_t f = 0; f < files.size(); ++f) {
        std::string uri =
            "file:///bench/ws/" + std::to_string(f) + files[f].extension;
        const CoreServices& core = shared.serviceRegistry->getServices(uri);
        held.push_back(unparsed_input(core, std::move(uri), files[f].text));
        docs.addDocument(held.back());
        all.push_back(held.back().get());
      }

      {
        PhaseClock clock;
        clock.listen(*shared.documentBuilder, false);
        std::this_thread::sleep_for(pause);
        clock.start();
        builder.build(all, cursiv::kNoCancel);
        for (const Document* d : all) {
          if (d->state.load() != DocumentState::Validated)
            refused(languageId, "left below Validated by the builder");
          if (d->parseRecovered())
            refused(languageId, "refused by the parser inside the workspace");
        }
        if (!clock.reached(DocumentState::Validated))
          refused(languageId, "the build drained no Validated phase");
        timings.push_back(
            MultiPoint{.workers = workers,
                       .totalMs = clock.span(DocumentState::Validated),
                       .linkMs = clock.span(DocumentState::IndexedContent,
                                            DocumentState::Validated)});
      }
      if (i + 1 == iterations) {
        dump_build(std::string("multi-") + languageId + "-" +
                       std::to_string(files.size()) + "-w" +
                       std::to_string(workers),
                   all);
        if (workers == workerPoints.front()) row.count_documents(all);
      }
    }
    std::ranges::sort(timings, {}, &MultiPoint::totalMs);
    row.points.push_back(pause.count() > 0 ? timings[timings.size() / 2]
                                           : timings.front());
  }
}

// Providers run on one validated document under the workspace read lock.
// Building, position selection and lock acquisition are outside timed calls.
void lsp_stages(int iterations, SharedLspServices& shared,
                const LspServices& services, const Document& document,
                Row& row);

template <class Shared, auto register_>
std::unique_ptr<Shared> language_host(std::size_t workers = 0) {
  auto shared = std::make_unique<Shared>();
  shared->taskScheduler = std::make_unique<TaskScheduler>(workers);
  installDefaultSharedLspServices(*shared);
  register_(*shared);
  if (shared->serviceRegistry->all().empty())
    refused("language", "not registered for the benchmark");
  return shared;
}

template <class Shared, auto register_>
void measure_lsp(int iterations, const std::string& src, Row& row) {
  auto shared = language_host<Shared, register_>(row.singleWorkers);
  warm_pool(*shared->taskScheduler, row.singleWorkers);
  const CoreServices& core = *shared->serviceRegistry->all().front();
  const auto* services = dynamic_cast<const LspServices*>(&core);
  if (services == nullptr)
    refused(row.language.c_str(), "missing LSP services");
  const auto& meta = core.languageMetaData;
  const std::string extension =
      meta.fileExtensions.empty() ? "" : meta.fileExtensions.front();
  auto held = unparsed_input(core, "file:///bench/main" + extension, src);
  shared->documents->addDocument(held);
  Document* document = held.get();
  shared->documentBuilder->build(std::span<Document* const>(&document, 1),
                                 cursiv::kNoCancel);
  if (document->state.load() != DocumentState::Validated ||
      document->parseRecovered())
    refused(meta.languageId.c_str(), "not validated before the LSP probes");
  shared->workspaceLock->read(
      [&] { lsp_stages(iterations, *shared, *services, *document, row); },
      cursiv::kNoCancel);
}

}  // namespace detail

// Metadata strings must outlive the descriptor. The registration hook is the
// language server's hook, including its custom providers and validation checks.
template <class Shared, auto register_>
Language makeLanguage(const char* name, const char* languageId,
                      const char* extension,
                      std::string (*corpus)(std::size_t) = nullptr,
                      std::string (*multiFile)(std::size_t,
                                               std::size_t) = nullptr,
                      Refs multiRefs = Refs::Intra,
                      std::string (*companion)(std::string_view) = nullptr,
                      const char* companionExtension = "") {
  Language language{
      name,
      languageId,
      extension,
      corpus,
      +[](const std::string& src) {
        auto shared = detail::language_host<Shared, register_>();
        const CoreServices& core = *shared->serviceRegistry->all().front();
        detail::parse_probe(core.languageMetaData.languageId.c_str(),
                            *core.parser, src);
      },
      +[](int iterations, bool resident, std::chrono::milliseconds pause,
          std::size_t workers, std::span<const detail::Source> sources,
          detail::Row& row) {
        auto shared = detail::language_host<Shared, register_>();
        const auto& meta =
            shared->serviceRegistry->all().front()->languageMetaData;
        detail::ws_stages<Shared>(iterations, resident, pause, workers,
                                  meta.languageId.c_str(), sources, row,
                                  register_);
      },
      multiFile,
      nullptr,
      multiRefs,
      &detail::measure_lsp<Shared, register_>,
      companion,
      companionExtension};
  if (multiFile != nullptr)
    language.multi = +[](int iterations, std::chrono::milliseconds pause,
                         std::span<const detail::Source> files,
                         const std::vector<std::size_t>& workers,
                         detail::MultiRow& row) {
      auto shared = detail::language_host<Shared, register_>();
      const auto& meta =
          shared->serviceRegistry->all().front()->languageMetaData;
      detail::multi_stages<Shared>(iterations, pause, meta.languageId.c_str(),
                                   files, workers, row, register_);
    };
  return language;
}

// A language executable needs only its shared services and registration hook.
// Optional generators enable the sizes and the multi-document worker curve.
template <class Shared, auto register_>
int runLanguage(int argc, char** argv,
                std::string (*corpus)(std::size_t) = nullptr,
                std::string (*multiFile)(std::size_t, std::size_t) = nullptr,
                Refs multiRefs = Refs::Intra) try {
  auto host = detail::language_host<Shared, register_>();
  const auto& metadata = host->serviceRegistry->all().front()->languageMetaData;
  const char* extension = metadata.fileExtensions.empty()
                              ? ""
                              : metadata.fileExtensions.front().c_str();
  const Language language = makeLanguage<Shared, register_>(
      metadata.languageId.c_str(), metadata.languageId.c_str(), extension,
      corpus, multiFile, multiRefs);
  return run(argc, argv, std::span<const Language>(&language, 1));
} catch (const detail::Stop& stop) {
  return stop.status;
}

}  // namespace cursiv::bench
