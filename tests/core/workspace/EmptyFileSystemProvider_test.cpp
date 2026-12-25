#include "cursiv/workspace/EmptyFileSystemProvider.hpp"

#include <string_view>
#include <vector>

#include "cursiv/Check.hpp"
#include "cursiv/workspace/FileSystemProvider.hpp"
#include "support/Throws.hpp"
namespace {

// Every read fails and nothing exists -- what an embedder installs when
// documents only ever arrive as text.
void an_empty_workspace_has_no_disk() {
  const cursiv::EmptyFileSystemProvider fs;
  CHECK(!fs.exists("file:///a/b.txt"));
  CHECK(support::throws<cursiv::FileSystemError>(
      [&] { (void)fs.readFile("file:///a/b.txt"); }));
  CHECK(support::throws<cursiv::FileSystemError>(
      [&] { (void)fs.readBinary("file:///a/b.txt"); }));
  CHECK(support::throws<cursiv::FileSystemError>(
      [&] { (void)fs.stat("file:///a/b.txt"); }));
  // Not an error: an empty workspace has directories with nothing in them.
  CHECK(fs.readDirectory("file:///a").empty());
}

}  // namespace

int main() {
  an_empty_workspace_has_no_disk();
  return cursiv::test::report("EmptyFileSystemProvider_test");
}
