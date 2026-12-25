#include "cursiv/workspace/MemoryFileSystemProvider.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <iterator>
#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "cursiv/utils/UriUtils.hpp"
#include "cursiv/workspace/FileSystemProvider.hpp"

namespace cursiv {

namespace {

// Both spellings of one folder name it: `mem:/src` and `mem:/src/` differ by a
// byte and by nothing else.
[[nodiscard]] std::string folder_prefix(std::string_view uri) {
  std::string prefix = normalizeUri(uri);
  if (!prefix.empty() && prefix.back() != '/') prefix.push_back('/');
  return prefix;
}

// The text stored under `uri`, which both reads copy into what they return.
[[nodiscard]] const std::string& stored(
    const std::map<std::string, std::string, std::less<>>& files,
    std::string_view uri) {
  const auto it = files.find(normalizeUri(uri));
  if (it == files.end())
    throw FileSystemError("cursiv: cannot read '" + std::string(uri) + "'");
  return it->second;
}

}  // namespace

void MemoryFileSystemProvider::addFile(std::string_view uri, std::string text) {
  _files.insert_or_assign(normalizeUri(uri), std::move(text));
}

void MemoryFileSystemProvider::erase(std::string_view uri) {
  if (uri.empty()) return;
  const std::string prefix = folder_prefix(uri);
  _files.erase(normalizeUri(uri));
  auto at = _files.lower_bound(prefix);
  while (at != _files.end() && at->first.starts_with(prefix)) {
    if (containsUri(prefix, at->first))
      at = _files.erase(at);
    else
      ++at;
  }
}

bool MemoryFileSystemProvider::isFolder(std::string_view uri) const {
  const std::string prefix = folder_prefix(uri);
  for (auto at = _files.lower_bound(prefix);
       at != _files.end() && at->first.starts_with(prefix); ++at)
    if (containsUri(prefix, at->first)) return true;
  return false;
}

FileSystemNode MemoryFileSystemProvider::stat(std::string_view uri) const {
  std::string key = normalizeUri(uri);
  if (_files.contains(key)) return {true, false, std::move(key)};
  if (isFolder(key)) return {false, true, std::move(key)};
  throw FileSystemError("cursiv: nothing at '" + std::string(uri) + "'");
}

bool MemoryFileSystemProvider::exists(std::string_view uri) const {
  const std::string key = normalizeUri(uri);
  return _files.contains(key) || isFolder(key);
}

std::vector<std::uint8_t> MemoryFileSystemProvider::readBinary(
    std::string_view uri) const {
  const std::string& text = stored(_files, uri);
  return {text.begin(), text.end()};
}

std::string MemoryFileSystemProvider::readFile(std::string_view uri) const {
  return stored(_files, uri);
}

std::vector<FileSystemNode> MemoryFileSystemProvider::readDirectory(
    std::string_view uri) const {
  if (!stat(uri).isDirectory)
    throw FileSystemError("cursiv: no folder at '" + std::string(uri) + "'");
  std::vector<FileSystemNode> nodes;
  const std::string prefix = folder_prefix(uri);
  // The keys under one prefix are a contiguous run of an ordered map: the walk
  // starts at its edge and stops at the first key that leaves it.
  for (auto at = _files.lower_bound(prefix); at != _files.end(); ++at) {
    const std::string_view name(at->first);
    if (!name.starts_with(prefix)) break;
    if (!containsUri(prefix, name)) continue;
    const std::string_view rest = name.substr(prefix.size());
    // Keep repeated separators in the URI, but descend by a nonempty name.
    const std::size_t first = rest.find_first_not_of('/');
    if (first == std::string_view::npos) continue;
    const std::size_t slash = rest.find('/', first);
    if (slash == std::string_view::npos) {
      nodes.push_back({.isFile = true, .isDirectory = false, .uri = at->first});
      continue;
    }
    // A deeper key implies the folder between, added once: the walk skips past
    // its last key, as `0` sorts right after `/`.
    std::string child(name.substr(0, prefix.size() + slash + 1));
    child.back() = '0';
    at = std::prev(_files.lower_bound(child));
    child.pop_back();
    if (_files.contains(child)) continue;
    nodes.push_back(
        {.isFile = false, .isDirectory = true, .uri = std::move(child)});
  }
  return nodes;
}

}  // namespace cursiv
