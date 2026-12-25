#include "cursiv/rpc/ByteStream.hpp"

#include <fcntl.h>

#ifdef _WIN32
#include <io.h>

#include <algorithm>
#else
#include <unistd.h>
#endif

#include <cerrno>
#include <cstddef>
#include <cstdio>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <system_error>

namespace cursiv {

bool ByteStream::readLine(std::string& line) {
  line.clear();
  for (;;) {
    const std::size_t newline = _ahead.find('\n');
    line += _ahead.substr(0, newline);
    if (newline != std::string_view::npos) {
      _ahead.remove_prefix(newline + 1);
      return true;
    }
    _ahead = {_buffer.data(), readSome(_buffer)};
    // The last line may lack its newline.
    if (_ahead.empty()) return !line.empty();
  }
}

bool ByteStream::read(std::span<char> out) {
  const std::size_t held = _ahead.copy(out.data(), out.size());
  _ahead.remove_prefix(held);
  for (out = out.subspan(held); !out.empty();) {
    const std::size_t count = readSome(out);
    if (count == 0) return false;
    out = out.subspan(count);
  }
  return true;
}

void ByteStream::send(std::string_view message) {
  const std::scoped_lock lock(_sendMutex);
  if (_sendFailed) return;
  try {
    write(message);
  } catch (...) {
    _sendFailed = true;
  }
}

namespace {

[[noreturn]] void throw_errno(const char* what) {
  throw std::system_error(errno, std::generic_category(), what);
}

}  // namespace

detail::StdioStream::StdioStream() {
#ifdef _WIN32
  (void)_setmode(_fileno(stdin), _O_BINARY);
  _output = _fdopen(_dup(_fileno(stdout)), "wb");
  (void)_dup2(_fileno(stderr), _fileno(stdout));
#elif !defined(__wasi__)
  _output = ::fdopen(::fcntl(STDOUT_FILENO, F_DUPFD_CLOEXEC, 3), "wb");
  (void)::dup2(STDERR_FILENO, STDOUT_FILENO);
#endif
  if (_output == nullptr) throw_errno("cannot open the standard output");
  if (_output == stdout) return;
  (void)std::fflush(stdout);
  (void)std::setvbuf(stdout, nullptr, _IONBF, 0);
}

detail::StdioStream::~StdioStream() noexcept {
  if (_output != stdout) (void)std::fclose(_output);
}

std::size_t detail::StdioStream::readSome(std::span<char> out) {
  for (;;) {
#ifdef _WIN32
    const auto count = _read(_fileno(stdin), out.data(),
                             static_cast<unsigned>(std::min<std::size_t>(
                                 out.size(), std::size_t{1} << 30)));
#else
    const auto count = ::read(STDIN_FILENO, out.data(), out.size());
#endif
    if (count >= 0) return static_cast<std::size_t>(count);
    if (errno != EINTR) throw_errno("cannot read the standard input");
  }
}

void detail::StdioStream::write(std::string_view message) {
  if (std::fwrite(message.data(), 1, message.size(), _output) !=
          message.size() ||
      std::fflush(_output) != 0)
    throw_errno("cannot write the standard output");
}

}  // namespace cursiv
