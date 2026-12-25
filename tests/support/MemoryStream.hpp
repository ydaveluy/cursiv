// A stream of bytes in memory, between two threads of a test.
#pragma once

#include <condition_variable>
#include <cstddef>
#include <mutex>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>

#include "cursiv/rpc/ByteStream.hpp"

namespace support {

// One direction of a stream.
struct Channel {
  std::mutex mutex;
  std::condition_variable ready;
  std::string bytes;
  bool closed = false;
  void close() {
    const std::scoped_lock lock(mutex);
    closed = true;
    ready.notify_all();
  }
};

class MemoryStream final : public cursiv::ByteStream {
 public:
  MemoryStream(Channel& input, Channel& output)
      : _input(input), _output(output) {}

 private:
  std::size_t readSome(std::span<char> out) override {
    std::unique_lock lock(_input.mutex);
    _input.ready.wait(lock,
                      [&] { return _input.closed || !_input.bytes.empty(); });
    const std::size_t count = _input.bytes.copy(out.data(), out.size());
    _input.bytes.erase(0, count);
    return count;
  }
  void write(std::string_view message) override {
    const std::scoped_lock lock(_output.mutex);
    if (_output.closed) throw std::runtime_error("closed test stream");
    _output.bytes += message;
    _output.ready.notify_all();
  }

  Channel& _input;
  Channel& _output;
};

}  // namespace support
