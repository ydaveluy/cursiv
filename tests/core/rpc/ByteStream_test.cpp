#include "cursiv/rpc/ByteStream.hpp"

#include <algorithm>
#include <cstddef>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

#include "cursiv/Check.hpp"

namespace {

// Gives `input` a few bytes at a time, and refuses to write once `full`.
class Pieces final : public cursiv::ByteStream {
 public:
  Pieces(std::string input, std::size_t piece)
      : _input(std::move(input)), _piece(piece) {}

  std::string written;
  bool full = false;

 private:
  std::size_t readSome(std::span<char> out) override {
    const std::size_t count =
        _input.copy(out.data(), std::min(out.size(), _piece));
    _input.erase(0, count);
    return count;
  }
  void write(std::string_view message) override {
    if (full) throw std::runtime_error("no room");
    written += message;
  }

  std::string _input;
  std::size_t _piece;
};

// Whatever the pieces it arrives in, a line longer than the buffer included.
void lines_and_bytes_are_read_in_turn() {
  const std::string line(10'000, 'x');
  for (const std::size_t piece : {1, 7, 5'000, 100'000}) {
    Pieces stream("first\n\n" + line + "\nab" + line + "rest", piece);
    std::string read = "former";
    CHECK(stream.readLine(read) && read == "first");
    CHECK(stream.readLine(read) && read.empty());
    CHECK(stream.readLine(read) && read == line);
    std::string bytes(2, '\0');
    CHECK(stream.read(bytes) && bytes == "ab");
    bytes.resize(line.size());
    CHECK(stream.read(bytes) && bytes == line);
    // The last line may lack its newline.
    CHECK(stream.readLine(read) && read == "rest");
    CHECK(!stream.readLine(read));
  }
}

void bytes_missing_at_the_end_are_told() {
  Pieces stream("abc", 2);
  std::string bytes(4, '\0');
  CHECK(!stream.read(bytes));
  CHECK(stream.read({}));
}

// Half a message may have gone out: nothing may follow it.
void nothing_is_sent_after_a_failure() {
  Pieces stream("", 1);
  stream.send("a");
  CHECK(!stream.sendFailed());
  stream.full = true;
  stream.send("b");
  CHECK(stream.sendFailed());
  stream.full = false;
  stream.send("c");
  CHECK(stream.sendFailed() && stream.written == "a");
}

}  // namespace

int main() {
  cursiv::test::countExpectations();
  lines_and_bytes_are_read_in_turn();
  bytes_missing_at_the_end_are_told();
  nothing_is_sent_after_a_failure();
  return cursiv::test::report("ByteStream_test");
}
