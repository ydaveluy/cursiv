// The in-memory file system: stat/exists over files and synthesized
// folders, the two-level walk, and what removing a file takes back down.

#include "cursiv/workspace/MemoryFileSystemProvider.hpp"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "cursiv/Check.hpp"
#include "cursiv/workspace/FileSystemProvider.hpp"
#include "support/Throws.hpp"
namespace {

void stat_and_exists_tell_files_from_folders() {
  cursiv::MemoryFileSystemProvider fs;
  fs.addFile("mem:///w/a.txt", "hi");
  fs.addFile("mem:///w/sub/b.txt", "x");

  CHECK(fs.stat("mem:///w/a.txt").isFile);
  CHECK(!fs.stat("mem:///w/a.txt").isDirectory);
  CHECK(fs.stat("mem:///w/sub").isDirectory);
  CHECK(!fs.stat("mem:///w/sub").isFile);
  CHECK(fs.exists("mem:///w/a.txt"));
  CHECK(fs.exists("mem:///w/sub"));
  CHECK(!fs.exists("mem:///w/nope"));
  CHECK(support::throws<cursiv::FileSystemError>(
      [&] { (void)fs.stat("mem:///w/nope"); }));
}

// A key that is itself a file also answers as the root of the deeper keys
// under it: the exact match wins, so it never reports as a folder.
void a_file_can_also_be_a_folders_root() {
  cursiv::MemoryFileSystemProvider fs;
  fs.addFile("mem:///w/x", "leaf");
  fs.addFile("mem:///w/x/y", "child");

  const cursiv::FileSystemNode node = fs.stat("mem:///w/x");
  CHECK(node.isFile);
  CHECK(!node.isDirectory);
  CHECK(fs.readFile("mem:///w/x") == "leaf");
}

// One level only: a deeper key is folded into the folder between, not listed
// itself.
void read_directory_walks_one_level() {
  cursiv::MemoryFileSystemProvider fs;
  fs.addFile("mem:///w/a.txt", "1");
  fs.addFile("mem:///w/sub/b.txt", "2");
  fs.addFile("mem:///w/sub/deep/c.txt", "3");
  fs.addFile("mem:///w/sub/deep/d.txt", "4");
  // Names that sort right before and right after the folder's keys.
  fs.addFile("mem:///w/sub.txt", "5");
  fs.addFile("mem:///w/sub0/e.txt", "6");

  const std::vector<cursiv::FileSystemNode> top = fs.readDirectory("mem:///w");
  CHECK(top.size() == 4);
  if (top.size() == 4) {
    CHECK(top[0].isFile && top[0].uri == "mem:/w/a.txt");
    CHECK(top[1].isFile && top[1].uri == "mem:/w/sub.txt");
    CHECK(top[2].isDirectory && top[2].uri == "mem:/w/sub");
    CHECK(top[3].isDirectory && top[3].uri == "mem:/w/sub0");
  }
  // Trailing slash names the same folder.
  CHECK(fs.readDirectory("mem:///w/").size() == 4);

  const std::vector<cursiv::FileSystemNode> sub =
      fs.readDirectory("mem:///w/sub");
  CHECK(sub.size() == 2);
  CHECK(sub[0].isFile && sub[0].uri == "mem:/w/sub/b.txt");
  CHECK(sub[1].isDirectory && sub[1].uri == "mem:/w/sub/deep");
}

// As on a disk, what is absent or is a file has no listing.
void read_directory_refuses_what_is_no_folder() {
  cursiv::MemoryFileSystemProvider fs;
  fs.addFile("mem:///w/a.txt", "1");
  for (const std::string_view uri : {"mem:///w/nope", "mem:///w/a.txt"})
    CHECK(support::throws<cursiv::FileSystemError>(
        [&] { (void)fs.readDirectory(uri); }));
}

// A folder goes with what is under it; its sibling of a longer name stays.
void erase_takes_a_file_or_a_whole_folder() {
  cursiv::MemoryFileSystemProvider fs;
  fs.addFile("mem:///w/a.txt", "1");
  fs.addFile("mem:///w/sub/b.txt", "2");
  fs.addFile("mem:///w/sub/deep/c.txt", "3");
  fs.addFile("mem:///w/sub.txt", "4");

  CHECK(fs.readBinary("mem:///w/sub/b.txt") == std::vector<std::uint8_t>{'2'});
  fs.erase("");
  CHECK(fs.readDirectory("mem:///w").size() == 3);
  fs.erase("mem:///w/sub/");
  CHECK(!fs.exists("mem:///w/sub/b.txt") && !fs.exists("mem:///w/sub"));
  CHECK(fs.readFile("mem:///w/sub.txt") == "4");
  fs.erase("mem:///w/sub.txt");
  CHECK(fs.readDirectory("mem:///w").size() == 1);
}

void memory_folders_stay_within_their_authority() {
  cursiv::MemoryFileSystemProvider fs;
  fs.addFile("mem://host/w/a.ws", "A");
  CHECK(!fs.exists("mem:/"));
  CHECK(support::throws<cursiv::FileSystemError>(
      [&] { (void)fs.stat("mem:/"); }));
  fs.addFile("mem:/b.ws", "B");
  fs.addFile("mem:/.c.ws", "C");
  CHECK(fs.readDirectory("mem:/").size() == 2);
  fs.erase("mem:/");
  CHECK(!fs.exists("mem:/b.ws") && !fs.exists("mem:/.c.ws"));
  CHECK(fs.readFile("mem://host/w/a.ws") == "A");
}

void empty_segments_preserve_the_file_uri() {
  cursiv::MemoryFileSystemProvider fs;
  fs.addFile("mem:/w//a.ws", "A");
  fs.addFile("mem:/w///sub//b.ws", "B");
  const auto entries = fs.readDirectory("mem:/w");
  CHECK(entries.size() == 2);
  if (entries.size() != 2) return;
  CHECK(entries[0].isDirectory && entries[0].uri == "mem:/w///sub");
  CHECK(entries[1].isFile && entries[1].uri == "mem:/w//a.ws");
  const auto sub = fs.readDirectory(entries[0].uri);
  CHECK(sub.size() == 1 && sub[0].isFile && sub[0].uri == "mem:/w///sub//b.ws");
}

}  // namespace

int main() {
  stat_and_exists_tell_files_from_folders();
  a_file_can_also_be_a_folders_root();
  read_directory_walks_one_level();
  read_directory_refuses_what_is_no_folder();
  erase_takes_a_file_or_a_whole_folder();
  memory_folders_stay_within_their_authority();
  empty_segments_preserve_the_file_uri();
  return cursiv::test::report("MemoryFileSystemProvider_test");
}
