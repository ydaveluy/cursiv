#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdio>
#include <mutex>
#include <span>
#include <string>
#include <string_view>

namespace cursiv {

// The two-way stream of bytes between a server and its client. One thread
// reads, any thread sends.
class ByteStream {
 public:
  ByteStream() = default;
  ByteStream(const ByteStream&) = delete;
  ByteStream& operator=(const ByteStream&) = delete;
  virtual ~ByteStream() noexcept = default;

  // Reads the next line, without its newline, which the last one may lack.
  // False at the end of the input.
  [[nodiscard]] bool readLine(std::string& line);
  // Fills `out`. False when the input ends first.
  [[nodiscard]] bool read(std::span<char> out);

  // Writes a whole message. After one that failed nothing more is written, as
  // the client could not tell where the next one starts.
  void send(std::string_view message);
  [[nodiscard]] bool sendFailed() const noexcept { return _sendFailed; }

 protected:
  // Reads some of the next bytes, waiting for at least one, and answers how
  // many: 0 at the end of the input. Throws when the input fails.
  virtual std::size_t readSome(std::span<char> out) = 0;
  // Writes everything or throws.
  virtual void write(std::string_view message) = 0;

 private:
  std::array<char, 4096> _buffer{};
  // What `_buffer` holds that is not read yet.
  std::string_view _ahead;
  std::mutex _sendMutex;
  std::atomic<bool> _sendFailed = false;
};

namespace detail {

// The standard input and output of the process, which must ignore SIGPIPE.
// Except under WASI, what the process prints from then on goes to the standard
// error.
class StdioStream final : public ByteStream {
 public:
  StdioStream();
  ~StdioStream() noexcept override;

 private:
  std::size_t readSome(std::span<char> out) override;
  void write(std::string_view message) override;

  std::FILE* _output = stdout;
};

}  // namespace detail

}  // namespace cursiv
