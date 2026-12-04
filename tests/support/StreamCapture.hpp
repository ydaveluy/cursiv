#pragma once

#include <cerrno>
#include <cstdio>
#include <system_error>

#ifdef _WIN32
#include <io.h>
#else
#include <unistd.h>
#endif

namespace support {

namespace stream_capture {
#ifdef _WIN32
inline int file_no(std::FILE* file) { return _fileno(file); }
inline int duplicate(int fd) { return _dup(fd); }
inline int duplicate_to(int fd, int target) { return _dup2(fd, target); }
inline void close_fd(int fd) { _close(fd); }
#else
inline int file_no(std::FILE* file) { return fileno(file); }
inline int duplicate(int fd) { return dup(fd); }
inline int duplicate_to(int fd, int target) { return dup2(fd, target); }
inline void close_fd(int fd) { close(fd); }
#endif
}  // namespace stream_capture

// Capture stdout or stderr without changing the FILE object used by the writer.
inline int redirect_stream(std::FILE* stream, std::FILE* capture) {
  using namespace stream_capture;
  if (capture == nullptr) throw std::system_error(errno, std::generic_category(), "tmpfile");
  std::fflush(stream);
  const int target = file_no(stream);
  const int saved = duplicate(target);
  if (saved < 0) throw std::system_error(errno, std::generic_category(), "dup");
  if (duplicate_to(file_no(capture), target) < 0) {
    const int error = errno;
    close_fd(saved);
    throw std::system_error(error, std::generic_category(), "dup2");
  }
  return saved;
}

inline void restore_stream(std::FILE* stream, int saved) {
  using namespace stream_capture;
  std::fflush(stream);
  const int result = duplicate_to(saved, file_no(stream));
  const int error = errno;
  close_fd(saved);
  if (result < 0) throw std::system_error(error, std::generic_category(), "dup2");
}

}  // namespace support
