// Language benchmarks: a document build and its LSP providers, timed at
// several sizes, and N documents built at several pool widths. `--help`
// lists the options. A row compares only with rows of the same run.
//
// Env: CURSIV_BENCH_FILTER, CURSIV_BENCH_ITERATIONS, CURSIV_BENCH_FULL,
// CURSIV_BENCH_JSON, CURSIV_BENCH_BYTES (one size), CURSIV_IR_STAGE=api with
// CURSIV_IR_REPS (the parse alone, no clock, for instruction counts), and
// CURSIV_BENCH_DUMP=DIR (each row's diagnostics and resolutions).

#include <algorithm>
#include <bit>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <format>
#include <fstream>
#include <ios>
#include <iterator>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#ifdef __linux__
#include <sched.h>
#endif

#include "cursiv/LanguageBench.hpp"
#include "cursiv/execution/TaskScheduler.hpp"
#include "cursiv/utils/HostDirectory.hpp"
#include "cursiv/utils/JsonString.hpp"

namespace cursiv::bench {
namespace {

using detail::Shape;

struct StageInfo {
  const char* name;
  const char* unit;
  std::size_t detail::DocumentCounts::* count;
};

constexpr StageInfo kStages[detail::kStageCount] = {
    {"parse+index", "token", &detail::DocumentCounts::tokens},
    {"scopes", "AST node", &detail::DocumentCounts::nodes},
    {"link", "reference", &detail::DocumentCounts::references},
    {"validate", "AST node", &detail::DocumentCounts::nodes},
    {"build", "token", &detail::DocumentCounts::tokens}};

// The document sizes. A few KiB is what an editor reparses on a keystroke and
// shows the fixed costs; 128 MiB (`--full`) shows whether anything grows
// worse than linearly.
constexpr std::size_t kDefaultSizes[] = {
    std::size_t{16} << 10, std::size_t{256} << 10, std::size_t{4} << 20};
constexpr std::size_t kFullSizes[] = {
    std::size_t{16} << 10, std::size_t{256} << 10, std::size_t{4} << 20,
    std::size_t{32} << 20, std::size_t{128} << 20};

constexpr const char* shape_name(Shape shape) {
  switch (shape) {
    using enum Shape;
    case ManySmall:
      return "many-small";
    case Medium:
      return "medium";
    case FewLarge:
      return "few-large";
    case Mixed:
      return "mixed";
    case Count:
      break;
  }
  return "";
}

constexpr const char* refs_name(Refs r) {
  return r == Refs::Cross ? "cross" : "intra";
}

// The shapes, as file sizes summing to `budget`: 16 KiB files, 1 MiB files,
// four files (fewer than the workers), and 80 % of the bytes in 16 KiB files
// with the rest in 1 MiB ones.
std::vector<std::size_t> shape_files(Shape shape, std::size_t budget) {
  constexpr std::size_t kSmall = std::size_t{16} << 10;
  constexpr std::size_t kMedium = std::size_t{1} << 20;
  std::vector<std::size_t> files;
  // At least one file per component, or a small budget silently drops the
  // tail of the mixed shape. The budget then overshoots by less than one
  // file, which the row reports as its real byte count.
  const auto fill = [&](std::size_t each, std::size_t bytes) {
    if (bytes == 0 || each == 0) return;
    const std::size_t count = std::max<std::size_t>(bytes / each, 1);
    for (std::size_t i = 0; i < count; ++i) files.push_back(each);
  };
  switch (shape) {
    case Shape::ManySmall:
      fill(kSmall, budget);
      break;
    case Shape::Medium:
      fill(kMedium, budget);
      break;
    case Shape::FewLarge:
      fill(budget / 4, budget);
      break;
    case Shape::Mixed:
      fill(kSmall, budget * 4 / 5);
      fill(kMedium, budget / 5);
      break;
    case Shape::Count:
      break;
  }
  if (files.empty()) files.push_back(budget);
  return files;
}

// Repetitions shrink as the corpus grows, so a run takes minutes.
// `--iterations` overrides.
int iterations_for(std::size_t bytes) {
  if (bytes <= (std::size_t{256} << 10)) return 5;
  if (bytes <= (std::size_t{4} << 20)) return 3;
  if (bytes <= (std::size_t{32} << 20)) return 2;
  return 1;
}

std::string size_label(std::size_t bytes) {
  char buf[32];
  if (bytes >= (std::size_t{1} << 20) && bytes % (std::size_t{1} << 20) == 0)
    std::snprintf(buf, sizeof buf, "%zuMiB", bytes >> 20);
  else if (bytes >= (std::size_t{1} << 10) &&
           bytes % (std::size_t{1} << 10) == 0)
    std::snprintf(buf, sizeof buf, "%zuKiB", bytes >> 10);
  else
    std::snprintf(buf, sizeof buf, "%zuB", bytes);
  return buf;
}

}  // namespace
}  // namespace cursiv::bench

namespace cursiv::bench::detail {

void DocumentCounts::add_tree(const ParseResult& result) {
  result.cst().visitLeaves(
      [&](const CstLeaf& leaf) { tokens += is_token(leaf); });
  nodes += result.nodes().size();
}

void DocumentCounts::count_documents(std::span<Document* const> documents) {
  *this = {};
  for (const Document* document : documents) {
    const auto& result = document->parseResult;
    add_tree(result);
    diagnostics += document->diagnostics.size();
    if (result.references) {
      references += result.references->handles.size();
      result.references->visitResolved(
          result.references->handles, cursiv::kNoCancel,
          [&](TextOffset, TextOffset, const AstNode&, bool) { ++resolved; });
    }
  }
}

void parse_probe(const char* name, const cursiv::Parser& engine,
                 const std::string& src, DocumentCounts* counts) {
  {
    const cursiv::ParseResult r = engine.parse(src, cursiv::kNoCancel);
    if (!r.cst().accepted() || r.cst().recovered())
      refused(name, "refused by the parser");
    if (!r || r.value == nullptr) refused(name, "refused by the builder");
    if (counts) counts->add_tree(r);
  }

  // Instruction-count mode: the whole parse N times, no clock, for
  // `perf stat -e instructions:u`. `api` is the only stage.
  if (const char* stage = std::getenv("CURSIV_IR_STAGE")) {
    if (std::string_view(stage) != "api")
      refused(name,
              "CURSIV_IR_STAGE names a stage this harness does not "
              "isolate -- `api` is the whole parse");
    int reps = 1;
    if (const char* r = std::getenv("CURSIV_IR_REPS"))
      reps = std::max(1, std::atoi(r));
    std::size_t sink = 0;
    for (int i = 0; i < reps; ++i) {
      const cursiv::ParseResult r = engine.parse(src, cursiv::kNoCancel);
      if (!r) refused(name, "refused mid-measurement");
      sink += reinterpret_cast<std::uintptr_t>(r.value) & 1u;
    }
    std::printf("[ir] %s api reps=%d sink=%zu\n", name, reps, sink);
    return;
  }
}

// Prints the binary's age: a binary that was not rebuilt measures an older
// tree.
void print_binary_age() {
  std::error_code ec;
  const auto t = std::filesystem::last_write_time("/proc/self/exe", ec);
  if (ec) return;
  // `clock_cast` is missing from libc++: the two clocks are converted with one
  // reading of each, exact to the second.
  const auto sys =
      std::chrono::system_clock::now() +
      std::chrono::duration_cast<std::chrono::system_clock::duration>(
          t - std::filesystem::file_time_type::clock::now());
  const std::time_t tt = std::chrono::system_clock::to_time_t(sys);
  // Read once, before any thread starts.
  const std::tm* const local = std::localtime(&tt);
  if (local == nullptr) return;
  char buf[32];
  if (std::strftime(buf, sizeof buf, "%F %T", local) != 0)
    std::printf(
        "binary built %s -- stale unless newer than your last change"
        " (`cmake --build build --target bench`)\n",
        buf);
}

namespace {

std::size_t parse_size(std::string_view text) {
  char* end = nullptr;
  const std::string owned(text);
  const unsigned long long n = std::strtoull(owned.c_str(), &end, 10);
  auto bytes = static_cast<std::size_t>(n);
  if (end != nullptr && (*end == 'k' || *end == 'K'))
    bytes <<= 10;
  else if (end != nullptr && (*end == 'm' || *end == 'M'))
    bytes <<= 20;
  else if (end != nullptr && (*end == 'g' || *end == 'G'))
    bytes <<= 30;
  return bytes;
}

[[noreturn]] void usage_error(const std::string& message) {
  std::fprintf(stderr, "language_bench: %s\n", printable(message).c_str());
  std::fprintf(stderr,
               "usage: language_bench [--full] [--sizes L] [--iterations N]"
               " [--json P] [--csv P] [--dump-corpus D] [--corpus D]"
               " [--multi|--no-multi] [--multi-bytes N] [--workers L]"
               " [--single-workers N]"
               " [--rss] [--pause MS]"
               " [--list] [--file PATH] [filter]\n"
               "       <language>_bench [options] file [file ...]\n");
  throw Stop{2};
}

const char* env(const char* name) { return std::getenv(name); }

Options options(int argc, char** argv, std::span<const Language> languages) {
  Options o;
  std::vector<std::size_t> explicitSizes;
  bool singleWorkersGiven = false;
  const bool fileInputs =
      languages.size() == 1 && languages.front().corpus == nullptr;
  if (fileInputs) o.multi = false;

  const auto value = [&](int& i) -> std::string {
    if (i + 1 >= argc) usage_error(std::string(argv[i]) + " needs an argument");
    return argv[++i];
  };
  for (int i = 1; i < argc; ++i) {
    const std::string_view arg = argv[i];
    if (arg == "--help" || arg == "-h")
      o.help = true;
    else if (arg == "--file")
      o.files.push_back(value(i));
    else if (arg == "--") {
      while (++i < argc) o.files.emplace_back(argv[i]);
    } else if (arg == "--full")
      o.full = true;
    else if (arg == "--list")
      o.list = true;
    else if (arg == "--no-lsp")
      o.lsp = false;
    else if (arg == "--recovery")
      o.recovery = true;
    else if (arg == "--iterations")
      o.iterations = std::atoi(value(i).c_str());
    else if (arg == "--json")
      o.jsonPath = value(i);
    else if (arg == "--csv")
      o.csvPath = value(i);
    else if (arg == "--dump-corpus")
      o.dumpDir = value(i);
    else if (arg == "--corpus")
      o.corpusDir = value(i);
    else if (arg == "--pause") {
      const int ms = std::atoi(value(i).c_str());
      if (ms <= 0)
        usage_error("--pause needs a positive number of milliseconds");
      o.pause = std::chrono::milliseconds(ms);
    } else if (arg == "--rss") {
      o.rss = true;
      o.multi = false;
      o.iterations = 1;
    } else if (arg == "--exact")
      o.exact = true;
    else if (arg == "--no-multi")
      o.multi = false;
    else if (arg == "--multi") {
      o.stages = false;
      o.multi = true;
    } else if (arg == "--multi-bytes")
      o.multiBytes = parse_size(value(i));
    else if (arg == "--single-workers") {
      o.singleWorkers = static_cast<std::size_t>(std::stoull(value(i)));
      singleWorkersGiven = true;
    } else if (arg == "--workers") {
      std::stringstream in(value(i));
      std::string token;
      while (std::getline(in, token, ','))
        if (!token.empty())
          o.workers.push_back(static_cast<std::size_t>(std::stoull(token)));
    } else if (arg == "--sizes") {
      std::stringstream in(value(i));
      std::string token;
      while (std::getline(in, token, ','))
        if (!token.empty()) explicitSizes.push_back(parse_size(token));
    } else if (arg.starts_with("--")) {
      usage_error("unknown option " + std::string(arg));
    } else if (fileInputs) {
      o.files.emplace_back(arg);
    } else if (o.filter.empty()) {
      o.filter = arg;
    } else {
      usage_error("more than one filter given");
    }
  }

  if (o.filter.empty())
    if (const char* v = env("CURSIV_BENCH_FILTER")) o.filter = v;
  if (o.iterations <= 0)
    if (const char* v = env("CURSIV_BENCH_ITERATIONS"))
      o.iterations = std::atoi(v);
  if (o.jsonPath.empty())
    if (const char* v = env("CURSIV_BENCH_JSON")) o.jsonPath = v;
  if (!o.full && env("CURSIV_BENCH_FULL") != nullptr) o.full = true;

  if (o.help) return o;
  if (o.recovery) {
    if (o.files.empty() || env("CURSIV_IR_STAGE"))
      usage_error("--recovery requires workspace builds of input files");
    o.lsp = false;
  }
  if (!o.dumpDir.empty() && !o.corpusDir.empty())
    usage_error("--corpus cannot be combined with --dump-corpus");
  if (!o.files.empty()) {
    if (!o.dumpDir.empty() || !o.corpusDir.empty())
      usage_error(
          "input files cannot be combined with --corpus or --dump-corpus");
    if (!o.stages)
      usage_error("input files are measured individually; use --no-multi");
    o.multi = false;
    if (o.rss && o.files.size() != 1)
      usage_error("--rss measures one input file per process");
  }
  bool any = false;
  bool anyMulti = false;
  for (const Language& language : languages) {
    if (!selected(o, language.name)) continue;
    any = true;
    anyMulti |= language.multi != nullptr;
    if (!o.list && o.files.empty() && o.corpusDir.empty() &&
        language.corpus == nullptr)
      usage_error(
          "this language needs input files: <language>_bench [options] file "
          "[file ...]");
    if (!o.dumpDir.empty() && language.corpus == nullptr)
      usage_error("--dump-corpus requires a corpus generator");
    if (o.rss && language.workspace == nullptr)
      usage_error("--rss requires workspace stages on this target");
    if (o.recovery && language.workspace == nullptr)
      usage_error("--recovery requires workspace stages on this target");
  }
  if (!any) usage_error("the filter selects no language");
  if (!o.stages && !anyMulti)
    usage_error("--multi requires a multi-document corpus generator");
  if (!anyMulti) o.multi = false;

  // CURSIV_BENCH_BYTES keeps one size: one corpus, one figure, the only
  // shape an instruction count can be read from.
  if (!explicitSizes.empty()) {
    o.sizes = std::move(explicitSizes);
  } else if (const char* v = env("CURSIV_BENCH_BYTES")) {
    // A corpus smaller than this measures the generator's preamble, not the
    // language: statemachine alone opens with 70 declarations.
    o.sizes = {std::max<std::size_t>(
        static_cast<std::size_t>(std::strtoull(v, nullptr, 10)), 16u << 10)};
  } else if (o.full) {
    o.sizes.assign(std::begin(kFullSizes), std::end(kFullSizes));
  } else {
    o.sizes.assign(std::begin(kDefaultSizes), std::end(kDefaultSizes));
  }

  if (o.multiBytes == 0)
    o.multiBytes = o.full ? kFullMultiBytes : kDefaultMultiBytes;
  const std::size_t machine = cursiv::TaskScheduler::defaultWorkerCount();
  if (!singleWorkersGiven) o.singleWorkers = machine;
  if (o.workers.empty()) {
    // Sample up to four intervals per doubling, counting the caller as a
    // thread.
    for (std::size_t threads = 1; threads <= machine;
         threads += std::max<std::size_t>(1, std::bit_floor(threads) / 4))
      o.workers.push_back(threads - 1);
    o.workers.push_back(machine);
  }
  // One language, and the mode refuses rather than reports: the second
  // language of a run builds on an allocator the first already grew, so
  // its figures read low and look like a result.
  if (o.rss) {
    o.iterations = 1;
    if (o.files.empty() && o.sizes.size() != 1 && !o.list)
      usage_error("--rss needs exactly one corpus size (--sizes 16K)");
    // A name spelled whole is the answer, even where it is also the
    // beginning of another.
    for (const Language& language : languages)
      if (o.filter == language.name) o.filter = language.name;
    std::size_t n = 0;
    const char* first = nullptr;
    for (const Language& language : languages)
      if (o.filter == language.name) {
        n = 1;
        first = language.name;
        break;
      }
    if (n == 0)
      for (const Language& language : languages)
        if (selected(o, language.name)) {
          ++n;
          if (first == nullptr) first = language.name;
        }
    if (n == 0) usage_error("--rss: the filter selects no language");
    if (n > 1)
      usage_error(std::string("--rss measures one language at a time, and \"") +
                  o.filter + "\" selects " + std::to_string(n) +
                  " -- name one exactly (e.g. " + first + ")");
    o.filter = first;
    o.exact = true;
  }
  return o;
}

std::string corpus_path(const Options& o, const Language& language,
                        const std::string& label) {
  const std::string dir = o.corpusDir.empty() ? o.dumpDir : o.corpusDir;
  // Portable names: ASCII, one hyphen, the language's own extension.
  // Nothing a shell, a Windows path or a JSON string has to escape.
  return dir + "/" + language.name + "-" + label + language.extension;
}

std::string read_file(const std::string& path) {
  std::ifstream in(checked_path(path), std::ios::binary);
  if (!in) {
    std::fprintf(stderr, "language_bench: cannot read '%s': %s\n",
                 printable(path).c_str(), std::strerror(errno));
    throw Stop{1};
  }
  std::ostringstream out;
  out << in.rdbuf();
  return out.str();
}

// Written whole, down to the last flush, or the run fails.
void write_file(const std::string& path, std::string_view content) {
  std::ofstream out(checked_path(path), std::ios::binary);
  if (out) {
    out.write(content.data(), static_cast<std::streamsize>(content.size()));
    out.close();
  }
  if (!out) {
    std::fprintf(stderr, "language_bench: cannot write '%s': %s\n",
                 printable(path).c_str(), std::strerror(errno));
    throw Stop{1};
  }
}

double throughput(std::size_t bytes, double ms) {
  return ms > 0.0
             ? (static_cast<double>(bytes) / (1024.0 * 1024.0)) / (ms / 1000.0)
             : 0.0;
}

// Group large counts without changing the numeric JSON and CSV exports.
std::string grouped(std::uint64_t value) {
  const std::string digits = std::to_string(value);
  std::string out;
  for (std::size_t i = 0; i < digits.size(); ++i) {
    if (i != 0 && (digits.size() - i) % 3 == 0) out += ',';
    out += digits[i];
  }
  return out;
}

void print_document_counts(const DocumentCounts& counts) {
  std::printf("\n  Document\n");
  std::printf("    %-22s %s\n", "tokens", grouped(counts.tokens).c_str());
  std::printf("    %-22s %s\n", "AST nodes", grouped(counts.nodes).c_str());
  std::printf("    %-22s %s / %s\n", "resolved references",
              grouped(counts.resolved).c_str(),
              grouped(counts.references).c_str());
  std::printf("    %-22s %s\n", "diagnostics",
              grouped(counts.diagnostics).c_str());
}

void print_perf(const Row& row) {
  const PerfSample& p = row.perf[kBuild];
  if (!p.valid || row.bytes == 0) return;
  const auto bytes = static_cast<double>(row.bytes);
  std::printf("\n  Hardware (build)%s\n",
              p.scaled ? " — multiplexed counters, scaled" : "");
  std::printf("    %-22s %18s\n", "cycles", grouped(p.cycles).c_str());
  std::printf("    %-22s %18s\n", "instructions",
              grouped(p.instructions).c_str());
  std::printf("    %-22s %18.3f\n", "IPC",
              p.cycles != 0 ? static_cast<double>(p.instructions) /
                                  static_cast<double>(p.cycles)
                            : 0.0);
  std::printf("    %-22s %18.4f\n", "branch misses / byte",
              static_cast<double>(p.branchMisses) / bytes);
  std::printf("    %-22s %18.5f\n", "LLC misses / byte",
              static_cast<double>(p.cacheMisses) / bytes);
}

// Each resident delta is an interval of the same cold build.
void print_rss_row(const Row& row) {
  std::printf("\n[rss] %s-%s  %s B  one cold build\n", row.language.c_str(),
              printable(row.label).c_str(), grouped(row.bytes).c_str());
  std::printf("\n  %-14s %16s\n", "Stage", "resident (MiB)");
  for (std::size_t stage = 0; stage < kStageCount; ++stage) {
    if (!row.rss[stage].valid) continue;
    if (stage == kBuild) std::printf("\n");
    std::printf(
        "  %-14s %+16.1f\n", kStages[stage].name,
        static_cast<double>(row.rss[stage].current) / (1024.0 * 1024.0));
  }
  const RssSample& r = row.rss[kBuild];
  if (r.valid && row.bytes != 0) {
    if (!r.peakValid)
      std::printf("\n  %-22s %12s\n", "peak added", "n/a");
    else
      std::printf("\n  %-22s %12.1f MiB%s\n", "peak added",
                  static_cast<double>(r.peak) / (1024.0 * 1024.0),
                  row.rssPeakReset ? "" : "  (whole process, not reset)");
    std::printf(
        "  %-22s %12.2f\n", "resident / byte",
        static_cast<double>(r.current) / static_cast<double>(row.bytes));
  }
}

void print_row(const Row& row) {
  std::printf("\n[bench] %s-%s  %s B  %d iteration%s", row.language.c_str(),
              printable(row.label).c_str(), grouped(row.bytes).c_str(),
              row.iterations, row.iterations == 1 ? "" : "s");
  const bool paused = row.pause.count() > 0;
  if (paused)
    std::printf(", %lld ms idle before each",
                static_cast<long long>(row.pause.count()));
  std::printf("\n");
  const bool hardware = std::ranges::any_of(
      row.perf, [](const PerfSample& p) { return p.valid; });
  std::printf("\n  Pipeline\n");
  std::printf("    %-12s %11s %10s", "Stage",
              paused ? "Median (ms)" : "Best (ms)", "MiB/s");
  if (hardware)
    std::printf("  |  %-9s %10s  %12s", "Cost per", "Cycles", "Instructions");
  std::printf("\n");
  for (std::size_t stage = 0; stage < kStageCount; ++stage) {
    if (row.ms[stage] < 0.0) continue;
    if (stage == kBuild) std::printf("\n");
    const auto& info = kStages[stage];
    std::printf("    %-12s %11.3f %10.1f", info.name, row.ms[stage],
                throughput(row.bytes, row.ms[stage]));
    if (hardware) {
      std::printf("  |  %-9s", info.unit);
      const auto count = static_cast<double>(row.*info.count);
      const PerfSample& p = row.perf[stage];
      if (p.valid && count > 0)
        std::printf(" %10.2f  %12.2f", static_cast<double>(p.cycles) / count,
                    static_cast<double>(p.instructions) / count);
      else
        std::printf(" %10s  %12s", "n/a", "n/a");
    }
    std::printf("\n");
  }
  print_document_counts(row);
  print_perf(row);
  if (std::ranges::any_of(row.lsp, [](const ServiceMeasurement& service) {
        return service.ms >= 0;
      })) {
    std::printf(
        "\n  LSP providers (validated document, direct calls, %zu workers)\n",
        row.singleWorkers);
    const bool repeated = std::ranges::any_of(
        row.lsp,
        [](const ServiceMeasurement& service) { return service.samples > 1; });
    std::printf("    %-26s %s\n", "Service",
                repeated ? "duration (ms; min / avg / max)" : "duration (ms)");
    for (const ServiceMeasurement& service : row.lsp) {
      if (service.ms < 0) continue;
      std::printf("    %-26s %10.3f", service.name.c_str(),
                  service.samples > 1 ? service.min : service.ms);
      if (service.samples > 1)
        std::printf(" / %10.3f / %10.3f", service.ms, service.worst);
      std::printf("\n");
    }
  }
  std::printf("\n");
}

// The affinity mask, which the pool ignores: under `taskset` every width
// shares the pinned CPUs. Zero where the platform cannot say.
std::size_t usable_cpus() {
#ifdef __linux__
  if (cpu_set_t set; sched_getaffinity(0, sizeof set, &set) == 0)
    return static_cast<std::size_t>(CPU_COUNT(&set));
#endif
  return 0;
}

// The submitting thread is one of them; zero workers is one thread, inline.
double threads_of(std::size_t workers) {
  return static_cast<double>(workers + 1);
}

// The scaling curve: `speedup` against the serial point, `efficiency` that
// over the threads. `phase1` is `total - link`, both from the fastest build,
// or the median one after a pause.
void print_multi(const MultiRow& row) {
  std::printf("[multi] %s/%s refs=%s files=%zu bytes=%zu iterations=%d",
              row.language.c_str(), row.shape.c_str(), refs_name(row.refs),
              row.files, row.bytes, row.iterations);
  if (row.pause.count() > 0)
    std::printf(", %lld ms idle before each",
                static_cast<long long>(row.pause.count()));
  std::printf("\n");
  std::printf("  %7s %11s %13s %11s %11s %9s %11s\n", "workers", "total(ms)",
              "total(MiB/s)", "phase1(ms)", "link(ms)", "speedup",
              "efficiency");
  if (row.points.empty()) return;
  const double baseTotal = row.points.front().totalMs;
  const double baseLink = row.points.front().linkMs;
  const double baseThreads = threads_of(row.points.front().workers);
  for (const MultiPoint& point : row.points) {
    const double speedup =
        point.totalMs > 0.0 ? baseTotal / point.totalMs : 0.0;
    const double width = threads_of(point.workers) / baseThreads;
    std::printf("  %7zu %11.2f %13.1f %11.2f %11.2f %9.2f %11.2f\n",
                point.workers, point.totalMs,
                throughput(row.bytes, point.totalMs),
                point.totalMs - point.linkMs, point.linkMs, speedup,
                width > 0.0 ? speedup / width : 0.0);
  }
  const MultiPoint& widest = row.points.back();
  std::printf("\n  Link speedup: %.2fx at %zu workers\n",
              widest.linkMs > 0.0 ? baseLink / widest.linkMs : 0.0,
              widest.workers);
  std::printf("  Phase-1 speedup: %.2fx\n",
              (widest.totalMs - widest.linkMs) > 0.0
                  ? (baseTotal - baseLink) / (widest.totalMs - widest.linkMs)
                  : 0.0);
  print_document_counts(row);
  std::printf("\n");
}

// Names, paths and file names are free text, quotes and backslashes included.
std::string json_escape(std::string_view text) {
  std::string out;
  cursiv::detail::escape_json_string(text,
                                     [&](std::string_view s) { out += s; });
  return out;
}

std::string csv_field(std::string_view text) {
  if (text.find_first_of(",\"\r\n") == std::string_view::npos)
    return std::string(text);
  std::string out = "\"";
  for (const char c : text) {
    if (c == '"') out += '"';
    out += c;
  }
  return out + '"';
}

std::string multi_json(const std::vector<MultiRow>& rows) {
  std::string out = "  \"multi\": [\n";
  for (std::size_t i = 0; i < rows.size(); ++i) {
    const MultiRow& row = rows[i];
    out += R"(    {"language": ")" + json_escape(row.language) +
           R"(", "shape": ")" + json_escape(row.shape) + R"(", "refs": ")" +
           refs_name(row.refs) + R"(", "files": )" + std::to_string(row.files) +
           ", \"bytes\": " + std::to_string(row.bytes) +
           ", \"tokens\": " + std::to_string(row.tokens) +
           ", \"nodes\": " + std::to_string(row.nodes) +
           ", \"iterations\": " + std::to_string(row.iterations) +
           ", \"pause_ms\": " + std::to_string(row.pause.count()) +
           ", \"references\": " + std::to_string(row.references) +
           ", \"resolved\": " + std::to_string(row.resolved) +
           ", \"diagnostics\": " + std::to_string(row.diagnostics) +
           ", \"points\": [";
    for (std::size_t p = 0; p < row.points.size(); ++p) {
      char buf[128];
      std::snprintf(buf, sizeof buf,
                    R"(%s{"workers": %zu, "total_ms": %.6f, "link_ms": %.6f})",
                    p == 0 ? "" : ", ", row.points[p].workers,
                    row.points[p].totalMs, row.points[p].linkMs);
      out += buf;
    }
    out += "]}";
    if (i + 1 != rows.size()) out += ",";
    out += "\n";
  }
  out += "  ]";
  return out;
}

void write_multi_csv(const std::string& path,
                     const std::vector<MultiRow>& rows) {
  std::string out =
      "language,shape,refs,files,bytes,iterations,pause_ms,workers,"
      "total_ms,link_ms,phase1_ms,total_mibps,speedup,efficiency,"
      "references,resolved,diagnostics,tokens,nodes\n";
  for (const MultiRow& row : rows) {
    if (row.points.empty()) continue;
    const double baseTotal = row.points.front().totalMs;
    const double baseThreads = threads_of(row.points.front().workers);
    for (const MultiPoint& point : row.points) {
      const double speedup =
          point.totalMs > 0.0 ? baseTotal / point.totalMs : 0.0;
      const double width = threads_of(point.workers) / baseThreads;
      char buf[512];
      std::snprintf(buf, sizeof buf,
                    "%s,%zu,%zu,%d,%lld,%zu,%.6f,%.6f,%.6f,%.3f,%.4f,%.4f,"
                    "%zu,%zu,%zu,%zu,%zu\n",
                    refs_name(row.refs), row.files, row.bytes, row.iterations,
                    static_cast<long long>(row.pause.count()), point.workers,
                    point.totalMs, point.linkMs, point.totalMs - point.linkMs,
                    throughput(row.bytes, point.totalMs), speedup,
                    width > 0.0 ? speedup / width : 0.0, row.references,
                    row.resolved, row.diagnostics, row.tokens, row.nodes);
      out += csv_field(row.language) + "," + csv_field(row.shape) + "," + buf;
    }
  }
  write_file(path, out);
}

// `--csv PATH` also writes `PATH` with `-multi` before its extension: the
// two tables have different shapes, and one file carrying both is a file
// no CSV reader can open.
std::string companion_csv_path(const std::string& path,
                               std::string_view suffix) {
  const std::size_t dot = path.find_last_of('.');
  if (const std::size_t slash = path.find_last_of('/');
      dot == std::string::npos || (slash != std::string::npos && dot < slash))
    return path + std::string(suffix);
  return path.substr(0, dot) + std::string(suffix) + path.substr(dot);
}

// `null` outside `--rss`. In it, a figure the platform did not answer is
// `null` too, and `peak_reset` says whether the peak is the build's own.
std::string rss_json(const Row& row, bool resident) {
  if (!resident) return "null";
  std::string out = "{\"stages\": {";
  for (std::size_t stage = 0; stage < kStageCount; ++stage) {
    if (stage != 0) out += ", ";
    out += '"';
    out += kStages[stage].name;
    out += "\": ";
    out +=
        row.rss[stage].valid ? std::to_string(row.rss[stage].current) : "null";
  }
  const RssSample& build = row.rss[kBuild];
  out += "}, \"peak\": ";
  out += build.valid && build.peakValid ? std::to_string(build.peak) : "null";
  out += ", \"peak_reset\": ";
  out += row.rssPeakReset ? "true" : "false";
  return out + "}";
}

// The counts of the fastest counted build, per stage: `null` where the PMU did
// not answer or the stage has no figure.
std::string perf_json(const Row& row) {
  std::string out = "{";
  for (std::size_t stage = 0; stage < kStageCount; ++stage) {
    if (stage != 0) out += ", ";
    out += '"';
    out += kStages[stage].name;
    out += "\": ";
    const PerfSample& p = row.perf[stage];
    out += p.valid && row.ms[stage] >= 0.0
               ? R"({"cycles": )" + std::to_string(p.cycles) +
                     R"(, "instructions": )" + std::to_string(p.instructions) +
                     "}"
               : "null";
  }
  return out + "}";
}

void write_json(const std::string& path, const std::vector<Row>& rows,
                const std::vector<MultiRow>& multiRows, bool resident) {
  std::string out = "{\n  \"tool\": \"language_bench\",\n  \"rows\": [\n";
  for (std::size_t i = 0; i < rows.size(); ++i) {
    const Row& row = rows[i];
    out += R"(    {"language": ")" + json_escape(row.language) +
           R"(", "label": ")" + json_escape(row.label) + R"(", "bytes": )" +
           std::to_string(row.bytes) +
           ", \"tokens\": " + std::to_string(row.tokens) +
           ", \"nodes\": " + std::to_string(row.nodes) +
           ", \"iterations\": " + std::to_string(row.iterations) +
           ", \"pause_ms\": " + std::to_string(row.pause.count()) +
           R"(, "source": ")" + json_escape(row.source) + R"(", "stages": {)";
    for (std::size_t stage = 0; stage < kStageCount; ++stage) {
      if (stage != 0) out += ", ";
      out += "\"";
      out += kStages[stage].name;
      out += "\": ";
      if (row.ms[stage] < 0.0) {
        out += "null";
      } else {
        char buf[32];
        std::snprintf(buf, sizeof buf, "%.6f", row.ms[stage]);
        out += buf;
      }
    }
    out += "}";
    if (row.recovery) out += ", \"recovery\": true";
    out += std::format(
        R"(, "single_workers": {}, "references": {}, "resolved": {}, )"
        R"("diagnostics": {}, "rss": {}, "perf": {}, "lsp": {{)",
        row.singleWorkers, row.references, row.resolved, row.diagnostics,
        rss_json(row, resident), perf_json(row));
    for (std::size_t s = 0; s < row.lsp.size(); ++s) {
      const auto& service = row.lsp[s];
      if (s != 0) out += ", ";
      out += '"' + json_escape(service.name) + R"(": {"available": )";
      out += service.ms < 0
                 ? R"(false, "min_ms": null, "ms": null, "worst_ms": null)"
                 : "true";
      if (service.ms >= 0) {
        char buf[192];
        std::snprintf(buf, sizeof buf,
                      R"(, "min_ms": %.6f, "ms": %.6f, "worst_ms": %.6f)",
                      service.min, service.ms, service.worst);
        out += buf;
      }
      out += ", \"samples\": " + std::to_string(service.samples) +
             ", \"probes\": " + std::to_string(service.probes) +
             ", \"results\": " + std::to_string(service.results) + "}";
    }
    out += "}}";
    if (i + 1 != rows.size()) out += ",";
    out += "\n";
  }
  out += "  ],\n";
  out += multi_json(multiRows);
  out += ",\n  \"validate_absent\": \"";
  out += kValidateAbsentWhy;
  out += "\"\n}\n";
  write_file(path, out);
}

void write_csv(const std::string& path, const std::vector<Row>& rows,
               bool resident) {
  std::string out = "language,label,bytes,iterations,pause_ms";
  const auto columns = [&](const char* suffix) {
    for (const auto& stage : kStages) {
      out += ",";
      out += stage.name;
      out += suffix;
    }
  };
  columns("_ms");
  columns("_mibps");
  out += ",references,resolved,diagnostics";
  columns("_rss_bytes");
  out += ",rss_peak_bytes,rss_peak_reset,tokens,nodes";
  if (!rows.empty() && rows.front().recovery) out += ",recovery";
  out += "\n";
  for (const Row& row : rows) {
    out += csv_field(row.language) + "," + csv_field(row.label) + "," +
           std::to_string(row.bytes) + "," + std::to_string(row.iterations) +
           "," + std::to_string(row.pause.count());
    char buf[32];
    for (double m : row.ms) {
      if (m < 0.0) {
        out += ",";
        continue;
      }
      std::snprintf(buf, sizeof buf, ",%.6f", m);
      out += buf;
    }
    for (double m : row.ms) {
      if (m < 0.0) {
        out += ",";
        continue;
      }
      std::snprintf(buf, sizeof buf, ",%.3f", throughput(row.bytes, m));
      out += buf;
    }
    out += "," + std::to_string(row.references) + "," +
           std::to_string(row.resolved) + "," + std::to_string(row.diagnostics);
    // Empty outside `--rss`, and where the platform did not answer.
    for (const RssSample& sample : row.rss) {
      out += ",";
      if (resident && sample.valid) out += std::to_string(sample.current);
    }
    const RssSample& build = row.rss[kBuild];
    out += ",";
    if (resident && build.valid && build.peakValid)
      out += std::to_string(build.peak);
    out += ",";
    if (resident) out += row.rssPeakReset ? "true" : "false";
    out += "," + std::to_string(row.tokens) + "," + std::to_string(row.nodes);
    if (row.recovery) out += ",true";
    out += "\n";
  }
  write_file(path, out);
}

void write_lsp_csv(const std::string& path, const std::vector<Row>& rows) {
  std::string out =
      "language,label,source,service,available,min_ms,ms,worst_ms,samples,"
      "probes,results\n";
  for (const Row& row : rows)
    for (const auto& service : row.lsp) {
      out += csv_field(row.language) + "," + csv_field(row.label) + "," +
             csv_field(row.source) + "," + csv_field(service.name) + ",";
      if (service.ms < 0)
        out += "false,,,";
      else {
        char buf[192];
        std::snprintf(buf, sizeof buf, "true,%.6f,%.6f,%.6f", service.min,
                      service.ms, service.worst);
        out += buf;
      }
      out += "," + std::to_string(service.samples) + "," +
             std::to_string(service.probes) + "," +
             std::to_string(service.results) + "\n";
    }
  write_file(path, out);
}

// A generated text, then the companion its language builds beside it.
void add_generated(std::vector<Source>& sources, const Language& language,
                   std::string text) {
  std::string companion =
      language.companion != nullptr ? language.companion(text) : std::string();
  sources.push_back({std::move(text), language.extension});
  if (!companion.empty())
    sources.push_back({std::move(companion), language.companionExtension});
}

std::string multi_set_dir(const Language& language, Shape shape) {
  return std::string("multi/") + language.name + "-" + shape_name(shape);
}

std::string multi_file_path(const std::string& root, const Language& language,
                            Shape shape, std::size_t index) {
  return root + "/" + multi_set_dir(language, shape) + "/" +
         std::to_string(index) + language.extension;
}

// Generated, or read back from the dump -- the same set either way, because the
// shape is a pure function of (budget, shape) and the generator of (index,
// size). Nothing here samples a clock or a random source.
std::vector<std::string> multi_texts(const Options& o, const Language& language,
                                     Shape shape) {
  const std::vector<std::size_t> sizes = shape_files(shape, o.multiBytes);
  std::vector<std::string> files;
  files.reserve(sizes.size());
  for (std::size_t i = 0; i < sizes.size(); ++i)
    files.push_back(
        o.corpusDir.empty()
            ? language.multiFile(i, sizes[i])
            : read_file(multi_file_path(o.corpusDir, language, shape, i)));
  return files;
}

// Record the file names in the manifest so another benchmark run can reuse the
// corpus.
int dump_corpus(const Options& o, std::span<const Language> languages) {
  std::error_code ec;
  std::filesystem::create_directories(checked_path(o.dumpDir), ec);
  if (ec) {
    std::fprintf(stderr, "language_bench: cannot create '%s': %s\n",
                 printable(o.dumpDir).c_str(), ec.message().c_str());
    return 1;
  }
  std::string manifest =
      "{\n  \"tool\": \"language_bench --dump-corpus\",\n  \"payloads\": [\n";
  bool first = true;
  for (const Language& language : languages) {
    if (!selected(o, language.name)) continue;
    for (const std::size_t bytes : o.sizes) {
      const std::string label = size_label(bytes);
      const std::string text = language.corpus(bytes);
      const std::string path = corpus_path(o, language, label);
      write_file(path, text);
      std::fprintf(stderr, "  wrote %s (%zu B)\n", printable(path).c_str(),
                   text.size());
      if (!first) manifest += ",\n";
      first = false;
      manifest += R"(    {"language": ")" + json_escape(language.name) +
                  R"(", "languageId": ")" + json_escape(language.languageId) +
                  R"(", "extension": ")" + json_escape(language.extension) +
                  R"(", "label": ")" + label + R"(", "bytes": )" +
                  std::to_string(text.size()) + R"(, "file": ")" +
                  json_escape(std::string(language.name) + "-" + label +
                              language.extension) +
                  "\"}";
    }
  }
  manifest += "\n  ],\n  \"sets\": [\n";

  // The multi-document sets, one directory per (language, shape), on disk
  // so a single-threaded, async builder -- no worker curve of its
  // own -- can still be handed the same N files in one build.
  bool firstSet = true;
  if (o.multi) {
    for (const Language& language : languages) {
      if (!selected(o, language.name) || language.multiFile == nullptr)
        continue;
      for (std::size_t s = 0; s < static_cast<std::size_t>(Shape::Count); ++s) {
        const auto shape = static_cast<Shape>(s);
        const std::string dir =
            o.dumpDir + "/" + multi_set_dir(language, shape);
        std::filesystem::create_directories(checked_path(dir), ec);
        if (ec) {
          std::fprintf(stderr, "language_bench: cannot create '%s': %s\n",
                       printable(dir).c_str(), ec.message().c_str());
          return 1;
        }
        const std::vector<std::string> files = multi_texts(o, language, shape);
        std::size_t bytes = 0;
        for (std::size_t i = 0; i < files.size(); ++i) {
          write_file(multi_file_path(o.dumpDir, language, shape, i), files[i]);
          bytes += files[i].size();
        }
        std::fprintf(stderr, "  wrote %s (%zu files, %zu B)\n",
                     printable(dir).c_str(), files.size(), bytes);
        if (!firstSet) manifest += ",\n";
        firstSet = false;
        manifest += R"(    {"language": ")" + json_escape(language.name) +
                    R"(", "languageId": ")" + json_escape(language.languageId) +
                    R"(", "extension": ")" + json_escape(language.extension) +
                    R"(", "shape": ")" + shape_name(shape) + R"(", "refs": ")" +
                    refs_name(language.multiRefs) + R"(", "files": )" +
                    std::to_string(files.size()) +
                    ", \"bytes\": " + std::to_string(bytes) + R"(, "dir": ")" +
                    json_escape(multi_set_dir(language, shape)) + "\"}";
      }
    }
  }
  manifest += "\n  ]\n}\n";
  write_file(o.dumpDir + "/manifest.json", manifest);
  std::fprintf(stderr, "  wrote %s/manifest.json\n",
               printable(o.dumpDir).c_str());
  return 0;
}

}  // namespace
}  // namespace cursiv::bench::detail

int cursiv::bench::run(int argc, char** argv,
                       std::span<const Language> languages) try {
  cursiv::detail::enter_host_directory();
  const detail::Options o = detail::options(argc, argv, languages);
  if (o.help) {
    std::printf(
        "usage: %s [options] %s\n"
        "  --file PATH            measure a file (repeatable)\n"
        "  --iterations N         repetitions (best pipeline, LSP "
        "min/avg/max)\n"
        "  --json PATH            write JSON results\n"
        "  --csv PATH             write CSV results\n"
        "  --rss                  one input, one cold workspace build\n"
        "  --pause MS             idle before each timed build (median "
        "build)\n"
        "  --single-workers N     workers for document builds and LSP "
        "requests\n"
        "  --no-lsp               skip LSP provider timings\n"
        "  --recovery             require repaired input files, skip LSP "
        "probes\n"
        "  --list                 list languages and inputs\n"
        "  --sizes 16K,4M,...      generated corpus sizes\n"
        "  --full                 include 32MiB and 128MiB\n"
        "  --dump-corpus DIR      write generated corpora without measuring\n"
        "  --corpus DIR           read previously dumped corpora\n"
        "  --multi / --no-multi   generated multi-document lane only / skip "
        "it\n"
        "  --multi-bytes N        byte budget per generated workspace shape\n"
        "  --workers 0,1,3,7      workspace workers, excluding the caller\n",
        argv[0],
        languages.size() == 1 && languages.front().corpus == nullptr
            ? "file [file ...]"
            : "[filter]");
    return 0;
  }
  detail::print_binary_age();

  if (o.list) {
    for (const Language& language : languages) {
      if (!detail::selected(o, language.name)) continue;
      std::printf("%-14s id=%-18s ext=%s\n", language.name, language.languageId,
                  language.extension);
    }
    if (o.files.empty()) {
      const bool generated =
          std::ranges::any_of(languages, [&](const Language& language) {
            return detail::selected(o, language.name) &&
                   language.corpus != nullptr;
          });
      if (generated || !o.corpusDir.empty())
        for (const std::size_t bytes : o.sizes)
          std::printf("  size %-8s (%zu B, %d iterations)\n",
                      size_label(bytes).c_str(), bytes,
                      o.iterations > 0 ? o.iterations : iterations_for(bytes));
      else
        std::printf("  input: file [file ...]\n");
    } else {
      for (const std::string& path : o.files)
        std::printf("  file %s\n", detail::printable(path).c_str());
    }
    if (o.multi) {
      std::printf("  multi budget %s, workers",
                  size_label(o.multiBytes).c_str());
      for (const std::size_t w : o.workers) std::printf(" %zu", w);
      std::printf("\n");
      for (std::size_t s = 0;
           s < static_cast<std::size_t>(detail::Shape::Count); ++s) {
        const auto shape = static_cast<detail::Shape>(s);
        std::printf("    %-12s %zu files\n", shape_name(shape),
                    shape_files(shape, o.multiBytes).size());
      }
    }
    return 0;
  }

  if (!o.dumpDir.empty()) return detail::dump_corpus(o, languages);

  // Instruction-count mode repeats only the parser API, excluding workspace
  // builds and LSP probes from the process-wide count.
  const bool irMode = std::getenv("CURSIV_IR_STAGE") != nullptr;

  std::vector<detail::Row> rows;
  for (const Language& language : languages) {
    if (!detail::selected(o, language.name) || (!o.stages && !irMode)) continue;
    const auto measure = [&](std::string label,
                             std::vector<detail::Source> sources,
                             std::string origin) {
      const std::string& source = sources.front().text;
      detail::Row row;
      row.language = language.name;
      row.label = std::move(label);
      row.source = std::move(origin);
      for (const detail::Source& each : sources) row.bytes += each.text.size();
      row.iterations =
          o.iterations > 0 ? o.iterations : iterations_for(row.bytes);
      row.pause = o.pause;
      row.singleWorkers = o.singleWorkers;
      row.recovery = o.recovery;

      if (irMode) {
        language.parse(source, nullptr);
        return;
      }

      if (!o.rss && !o.recovery)
        language.parse(source, language.workspace ? nullptr : &row);
      if (language.workspace != nullptr)
        language.workspace(row.iterations, o.rss, o.pause, row.singleWorkers,
                           sources, row);
      if (!o.rss && o.lsp && language.lsp != nullptr)
        language.lsp(row.iterations, source, row);
      if (o.rss)
        detail::print_rss_row(row);
      else
        detail::print_row(row);
      std::fflush(stdout);
      rows.push_back(std::move(row));
    };
    if (!o.files.empty()) {
      for (const std::string& path : o.files)
        measure(std::filesystem::path(path).filename().string(),
                {{detail::read_file(path), language.extension}},
                "disk:" + path);
    } else {
      for (const std::size_t bytes : o.sizes) {
        const std::string label = size_label(bytes);
        std::vector<detail::Source> sources;
        detail::add_generated(
            sources, language,
            o.corpusDir.empty()
                ? language.corpus(bytes)
                : detail::read_file(detail::corpus_path(o, language, label)));
        measure(label, std::move(sources),
                o.corpusDir.empty()
                    ? "generated"
                    : "disk:" + detail::corpus_path(o, language, label));
      }
    }
  }

  // The multi-document lane runs after the stage rows: it is the expensive
  // half, and an interrupted run should still publish the cheap rows. Never
  // in instruction-count mode: the counter is process-wide.
  std::vector<detail::MultiRow> multiRows;
  if (o.multi && !irMode) {
    if (const std::size_t cpus = detail::usable_cpus(); cpus != 0) {
      const std::size_t widest = std::ranges::max(o.workers) + 1;
      if (widest > cpus)
        std::printf(
            "[multi] %zu CPU(s) usable by this process for %zu threads: the "
            "wider points time-share them and cannot scale\n",
            cpus, widest);
    }
    for (const Language& language : languages) {
      if (!detail::selected(o, language.name) || language.multi == nullptr)
        continue;
      for (std::size_t s = 0;
           s < static_cast<std::size_t>(detail::Shape::Count); ++s) {
        const auto shape = static_cast<detail::Shape>(s);
        std::vector<detail::Source> files;
        for (std::string& text : detail::multi_texts(o, language, shape))
          detail::add_generated(files, language, std::move(text));
        detail::MultiRow row;
        row.language = language.name;
        row.shape = shape_name(shape);
        row.refs = language.multiRefs;
        row.files = files.size();
        for (const detail::Source& file : files) row.bytes += file.text.size();
        row.iterations =
            o.iterations > 0 ? o.iterations : iterations_for(row.bytes);
        row.pause = o.pause;
        language.multi(row.iterations, row.pause, files, o.workers, row);
        detail::print_multi(row);
        std::fflush(stdout);
        multiRows.push_back(std::move(row));
      }
    }
  }

  if (!o.jsonPath.empty())
    detail::write_json(o.jsonPath, rows, multiRows, o.rss);
  if (!o.csvPath.empty()) {
    detail::write_csv(o.csvPath, rows, o.rss);
    if (std::ranges::any_of(
            rows, [](const detail::Row& row) { return !row.lsp.empty(); })) {
      detail::write_lsp_csv(detail::companion_csv_path(o.csvPath, "-lsp"),
                            rows);
    }
    if (!multiRows.empty())
      detail::write_multi_csv(detail::companion_csv_path(o.csvPath, "-multi"),
                              multiRows);
  }
  return 0;
} catch (const detail::Stop& stop) {
  return stop.status;
}
