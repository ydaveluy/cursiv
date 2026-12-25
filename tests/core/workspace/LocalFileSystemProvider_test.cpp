// How a workspace reads what it did not open: a `file:` URI names a path
// or the read fails, and nothing is ever guessed from a URI it cannot resolve.

#include "cursiv/workspace/LocalFileSystemProvider.hpp"

#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "cursiv/Check.hpp"
#include "cursiv/observability/ObservabilitySink.hpp"
#include "cursiv/services/CoreServices.hpp"
#include "cursiv/services/ServiceRegistry.hpp"
#include "cursiv/text/TextOffset.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/utils/UriUtils.hpp"
#include "cursiv/workspace/DefaultDocumentBuilder.hpp"
#include "cursiv/workspace/DefaultDocuments.hpp"
#include "cursiv/workspace/DefaultWorkspaceManager.hpp"
#include "cursiv/workspace/Documents.hpp"
#include "cursiv/workspace/FileSystemProvider.hpp"
#include "cursiv/workspace/WorkspaceFolder.hpp"
#include "support/ScratchFolder.hpp"
#include "support/Throws.hpp"
#include "support/WorkspaceWorld.hpp"
#include "support/World.hpp"
namespace {

using support::install;
using support::scratch_folder;

void a_uri_that_names_no_path_is_a_failed_read() {
  const cursiv::LocalFileSystemProvider fs;
  CHECK(support::throws<cursiv::FileSystemError>(
      [&] { (void)fs.readFile("http://example.com/a.txt"); }));
  CHECK(!fs.exists("http://example.com/a.txt"));
  CHECK(support::throws<cursiv::FileSystemError>(
      [&] { (void)fs.stat("untitled:one"); }));
}

// A name past ASCII reads back, and every URI spells it in UTF-8.
void a_name_past_ascii_reads_back() {
  const auto dir = scratch_folder("cursiv_fs_utf8");
  const auto folder = dir / std::filesystem::path(u8"caf\u00e9");
  std::filesystem::create_directories(folder);
  std::ofstream(folder / std::filesystem::path(u8"\u00e9.txt")) << "hello";
  const cursiv::LocalFileSystemProvider fs;
  const std::string folderUri =
      cursiv::pathToFileUri(dir.string()) + "/caf%C3%A9";
  const std::string fileUri = folderUri + "/%C3%A9.txt";
  CHECK(cursiv::pathToFileUri(dir.string() + "/caf\xC3\xA9") == folderUri);
  CHECK(fs.stat(folderUri).isDirectory);
  CHECK(fs.readFile(fileUri) == "hello");
  const auto nodes = fs.readDirectory(folderUri);
  CHECK(nodes.size() == 1 && nodes.front().uri == fileUri);
  std::filesystem::remove_all(dir);
}

// An editor drops the byte order mark of a file, so its text starts after it.
void a_byte_order_mark_is_not_text() {
  const std::filesystem::path file =
      std::filesystem::path(CURSIV_TEST_SCRATCH_DIR) / "cursiv_fs_bom.txt";
  std::ofstream(file, std::ios::binary) << "\xEF\xBB\xBFhello\xEF\xBB\xBF";
  const std::string uri = cursiv::pathToFileUri(file.string());
  const cursiv::LocalFileSystemProvider fs;
  CHECK(fs.readFile(uri) == "hello\xEF\xBB\xBF");
  CHECK(fs.readBinary(uri).size() == 11);
  std::filesystem::remove(file);
}

// A file is known from the listing of its folder alone: where the folder cannot
// be entered, the scan says the file cannot be read.
void a_file_out_of_reach_is_said() {
  const std::filesystem::path dir =
      std::filesystem::path(CURSIV_TEST_SCRATCH_DIR) / "cursiv_fs_locked";
  // An interrupted run leaves a folder that cannot be removed.
  std::error_code refused;
  std::filesystem::permissions(dir / "sub", std::filesystem::perms::owner_all,
                               refused);
  std::filesystem::remove_all(dir);
  std::filesystem::create_directories(dir / "sub");
  const std::filesystem::path file = dir / "sub" / "a.ws";
  std::ofstream(file) << "datatype A";
  std::filesystem::permissions(dir / "sub", std::filesystem::perms::owner_read,
                               refused);
  // The superuser and some systems enter it all the same.
  if (!refused && !std::ifstream(file).is_open()) {
    support::CoreWorkspace world;
    auto& shared = world.shared;
    install<cursiv::LocalFileSystemProvider>(shared.fileSystemProvider);
    const auto& log = support::capture_observations(shared);
    const cursiv::WorkspaceFolder folders[] = {
        {cursiv::pathToFileUri(dir.string()), "locked"}};
    shared.workspaceManager->initializeWorkspace(folders, cursiv::kNoCancel);
    CHECK(log.seen.size() == 1 &&
          log.seen[0].code ==
              cursiv::ObservationCode::WorkspaceDocumentReadFailed &&
          log.seen[0].uri == cursiv::pathToFileUri(file.string()));
    CHECK(shared.documents->all().empty());
    shared.readErrors = cursiv::SharedCoreServices::ReadErrors::Throw;
    CHECK(support::throws<cursiv::FileSystemError>([&] {
      shared.workspaceManager->initializeWorkspace(folders, cursiv::kNoCancel);
    }));
  }
  std::filesystem::permissions(dir / "sub", std::filesystem::perms::owner_all,
                               refused);
  std::filesystem::remove_all(dir);
}

void what_is_on_disk_reads_back() {
  const auto dir = scratch_folder("cursiv_fs_lane");
  std::filesystem::create_directory(dir / "sub");
  std::ofstream(dir / "a.txt") << "hello";

  const cursiv::LocalFileSystemProvider fs;
  const std::string fileUri = cursiv::pathToFileUri((dir / "a.txt").string());
  const std::string dirUri = cursiv::pathToFileUri(dir.string());

  CHECK(fs.exists(fileUri));
  CHECK(fs.readFile(fileUri) == "hello");
  CHECK(fs.readBinary(fileUri).size() == 5);

  const cursiv::FileSystemNode node = fs.stat(fileUri);
  CHECK(node.isFile);
  CHECK(!node.isDirectory);
  // The URI it reports is the canonical one, whatever spelling came in.
  CHECK(node.uri == fileUri);
  CHECK(fs.stat(dirUri).isDirectory);

  // Absent is false, not an error.
  CHECK(!fs.exists(cursiv::pathToFileUri((dir / "nope.txt").string())));
  CHECK(support::throws<cursiv::FileSystemError>([&] {
    (void)fs.readFile(cursiv::pathToFileUri((dir / "nope.txt").string()));
  }));
  // A folder is not readable as a file, and says so as this interface does.
  CHECK(support::throws<cursiv::FileSystemError>(
      [&] { (void)fs.readFile(dirUri); }));

  const std::vector<cursiv::FileSystemNode> entries = fs.readDirectory(dirUri);
  CHECK(entries.size() == 2);
  bool sawFile = false, sawDir = false;
  for (const cursiv::FileSystemNode& e : entries) {
    sawFile = sawFile || (e.isFile && e.uri == fileUri);
    sawDir = sawDir || e.isDirectory;
  }
  CHECK(sawFile);
  CHECK(sawDir);

  // A link to the parent is an entry, not a folder to traverse again. A link
  // is neither a file nor a folder, listed or asked alone: the scan and an
  // event about it see the same entry.
  std::error_code symlinkError;
  std::filesystem::create_directory_symlink(dir, dir / "sub" / "loop",
                                            symlinkError);
  if (!symlinkError) {
    const auto linked =
        fs.readDirectory(cursiv::pathToFileUri((dir / "sub").string()));
    CHECK(linked.size() == 1);
    CHECK(!linked.front().isDirectory && !linked.front().isFile);
    const cursiv::FileSystemNode loop = fs.stat(linked.front().uri);
    CHECK(!loop.isDirectory && !loop.isFile);
  }
  std::filesystem::create_symlink(dir / "a.txt", dir / "sub" / "b.ws",
                                  symlinkError);
  if (!symlinkError) {
    const cursiv::FileSystemNode link =
        fs.stat(cursiv::pathToFileUri((dir / "sub" / "b.ws").string()));
    CHECK(!link.isDirectory && !link.isFile);
  }

  std::filesystem::remove_all(dir);
}

// Only the length is set, where the file system can: no byte is written.
void a_file_no_document_can_hold_is_refused() {
  const auto dir = scratch_folder("cursiv_fs_large");
  std::ofstream(dir / "large") << "";
  std::error_code unsupported;
  std::filesystem::resize_file(
      dir / "large", std::uintmax_t{cursiv::kMaxDocument} + 1, unsupported);
  const cursiv::LocalFileSystemProvider fs;
  if (!unsupported)
    CHECK(support::throws<cursiv::FileSystemError>([&] {
      (void)fs.readFile(cursiv::pathToFileUri((dir / "large").string()));
    }));
  std::filesystem::remove_all(dir);
}

// An escaped NUL names no file: the system call would stop at it and read
// the file whose name ends there, under the URI of another.
void an_escaped_nul_names_no_file() {
  const auto dir = scratch_folder("cursiv_fs_nul");
  std::ofstream(dir / "secret") << "not a .ws file";
  const std::string uri =
      cursiv::pathToFileUri((dir / "secret").string()) + "%00.ws";
  CHECK(!cursiv::fileUriToPath(uri).has_value());
  const cursiv::LocalFileSystemProvider fs;
  CHECK(support::throws<cursiv::FileSystemError>(
      [&] { (void)fs.readFile(uri); }));
  std::filesystem::remove_all(dir);
}

#if defined(__linux__)
void size_is_a_hint_and_read_errors_are_reported() {
  const cursiv::LocalFileSystemProvider fs;
  // procfs exposes regular files whose advertised size is zero. No timing
  // dependency is needed to exercise a read beyond the initial allocation.
  if (std::filesystem::exists("/proc/self/status")) {
    CHECK(std::filesystem::file_size("/proc/self/status") == 0);
    CHECK(fs.readFile("file:///proc/self/status").starts_with("Name:"));
    CHECK(!fs.readBinary("file:///proc/self/status").empty());
  }
  // Reading the unmapped zero page fails with EIO, after open succeeds.
  if (std::filesystem::exists("/proc/self/mem"))
    CHECK(support::throws<cursiv::FileSystemError>(
        [&] { (void)fs.readBinary("file:///proc/self/mem"); }));
}
#endif

}  // namespace

int main() {
  a_uri_that_names_no_path_is_a_failed_read();
  a_byte_order_mark_is_not_text();
  a_file_out_of_reach_is_said();
  what_is_on_disk_reads_back();
  a_name_past_ascii_reads_back();
  a_file_no_document_can_hold_is_refused();
  an_escaped_nul_names_no_file();
#if defined(__linux__)
  size_is_a_hint_and_read_errors_are_reported();
#endif
  return cursiv::test::report("LocalFileSystemProvider_test");
}
