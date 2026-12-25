// An observation renders on one line, whatever thread publishes it.

#include "cursiv/observability/StderrObservabilitySink.hpp"

#include <cstddef>
#include <cstdio>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "cursiv/Check.hpp"
#include "cursiv/observability/ObservabilitySink.hpp"
#include "cursiv/observability/ObservationFormat.hpp"
#ifndef __wasi__
#include <unistd.h>
#endif

namespace {

void an_observation_is_one_line() {
  const cursiv::Observation observation{
      .severity = cursiv::ObservationSeverity::Warning,
      .code = cursiv::ObservationCode::WorkspaceDirectoryReadFailed,
      .message = "line one\nline two\r\nthree",
      .uri = "file:///w",
      .languageId = "ws"};
  const std::string line = cursiv::formatObservation(observation);
  CHECK(line.find('\n') == std::string::npos);
  CHECK(line.find('\r') == std::string::npos);
  CHECK(line.find("warning WorkspaceDirectoryReadFailed:") == 0);
  CHECK(line.find("uri=file:///w") != std::string::npos);
  CHECK(line.find("languageId=ws") != std::string::npos);
  // A NUL would end the line where a C string stops, and an escape would
  // steer the terminal: every control character is flattened.
  cursiv::Observation controls;
  controls.message = std::string("a\0b\x1b[2Jc", 8);
  controls.uri = std::string("file:///\0w", 10);
  const std::string flat = cursiv::formatObservation(controls);
  CHECK(flat.find("a b [2Jc") != std::string::npos);
  CHECK(flat.ends_with("uri=file:/// w"));
  // DEL and the C1 controls, a line break and an escape among them, are
  // control characters too; a letter that shares their bytes is kept.
  controls.message =
      "a\x7f"
      "b\xC2\x85"
      "c\xC2\x9B"
      "2Jd \xC3\xA9\xC4\x80";
  CHECK(cursiv::formatObservation(controls).find(
            "a b c 2Jd \xC3\xA9\xC4\x80") != std::string::npos);
}

// `publish` may run on any thread; the static mutex inside it is what keeps
// the header's promise that two threads' lines never splice into one.
#ifndef __wasi__
// Capturing the process's stderr needs dup/dup2, which WASI does not provide.
void concurrent_publishes_never_splice_two_lines() {
  std::fflush(stderr);
  const int saved = dup(fileno(stderr));
  std::FILE* const capture = std::tmpfile();
  dup2(fileno(capture), fileno(stderr));

  constexpr int kThreads = 8;
  constexpr int kPerThread = 300;
  constexpr int kRunLength = 64;
  cursiv::StderrObservabilitySink sink;
  std::vector<std::thread> threads;
  for (int t = 0; t < kThreads; ++t) {
    threads.emplace_back([&sink, t] {
      cursiv::Observation observation;
      observation.uri = std::string(kRunLength, static_cast<char>('A' + t));
      for (int i = 0; i < kPerThread; ++i) sink.publish(observation);
    });
  }
  for (std::thread& th : threads) th.join();

  std::fflush(stderr);
  dup2(saved, fileno(stderr));
  close(saved);
  std::rewind(capture);

  int lines = 0;
  bool corrupted = false;
  std::string line;
  for (int c = std::fgetc(capture); c != EOF; c = std::fgetc(capture)) {
    if (c != '\n') {
      line.push_back(static_cast<char>(c));
      continue;
    }
    if (!line.empty()) {
      ++lines;
      const std::size_t at = line.find("uri=");
      const std::string_view run = at == std::string::npos
                                       ? std::string_view{}
                                       : std::string_view(line).substr(at + 4);
      if (run.size() != static_cast<std::size_t>(kRunLength)) {
        corrupted = true;
      } else {
        for (const char ch : run)
          if (ch != run.front()) corrupted = true;
      }
    }
    line.clear();
  }
  std::fclose(capture);

  CHECK(!corrupted);
  CHECK(lines == kThreads * kPerThread);
}
#endif

}  // namespace

int main() {
  an_observation_is_one_line();
#ifndef __wasi__
  concurrent_publishes_never_splice_two_lines();
#endif
  return cursiv::test::report("StderrObservabilitySink_test");
}
