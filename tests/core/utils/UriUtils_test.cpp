// The one form every URI is compared and keyed in. Two spellings of one
// file must normalize to the same string: they name the same document.

#include "cursiv/utils/UriUtils.hpp"

#include <array>
#include <cstdio>
#include <filesystem>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

#include "cursiv/Check.hpp"
#include "cursiv/utils/FunctionRef.hpp"
#include "support/Throws.hpp"

namespace {

constexpr bool kWindowsPaths =
    std::filesystem::path::preferred_separator == '\\';

void the_scheme_is_recognized_whatever_its_case() {
  CHECK(cursiv::fileUriToPath("FILE:///a/b") ==
        cursiv::fileUriToPath("file:///a/b"));
  CHECK(cursiv::fileUriToPath("file:/").has_value());
}

// `file:/path` has no authority at all (RFC 8089): a Java client sends it
// where the folder scan sends `file:///path`, and both name one document.
void a_single_slash_names_the_same_file() {
  if constexpr (!kWindowsPaths)
    CHECK(cursiv::fileUriToPath("file:/a/b/c.txt").value() == "/a/b/c.txt");
  CHECK(cursiv::normalizeUri("file:/a/b/c.txt") == "file:///a/b/c.txt");
  CHECK(cursiv::equalsUri("file:/a/b/c.txt", "file:///a/b/c.txt"));
  CHECK(cursiv::normalizeUri("file:/a/b.ws?rev=2#name") ==
        "file:///a/b.ws?rev%3D2#name");
  CHECK(cursiv::containsUri("file:/a", "file:///a/b"));
  // No authority and no root: it is rooted, the scheme having no relative form.
  CHECK(cursiv::normalizeUri("file:a/b") == "file:///a/b");
}

// A name is read with its escapes decoded: an escaped dot is still the dot of
// an extension.
void an_escape_does_not_hide_an_extension() {
  CHECK(cursiv::uriExtension("file:///a/b%2Ecalc") == ".calc");
  CHECK(cursiv::uriFileName("file:///a/b%2Ecalc") == "b.calc");
  CHECK(cursiv::uriFileName("mem:///w/a%20b.ws") == "a b.ws");
  CHECK(cursiv::uriFileName("file:///a/c%2Fd") == "d");
  // A query is cut where it starts, before anything is decoded.
  CHECK(cursiv::uriFileName("file:///a/b%3Fc.ws?x#y") == "b?c.ws");
}

// The authority is written in lower case, userinfo apart: two spellings of one
// host are one place.
void a_host_is_lower_case() {
  CHECK(cursiv::normalizeUri("http://Host:80/A") == "http://host:80/A");
  CHECK(cursiv::normalizeUri("http://User@Host/a") == "http://User@host/a");
  CHECK(cursiv::normalizeUri("file://OtherHost/a") == "file://otherhost/a");
  CHECK(cursiv::equalsUri("http://HOST/a", "http://host/a"));
  CHECK(cursiv::containsUri("http://Host/a", "http://host/a/b"));
}

void an_empty_path_names_no_file() {
  CHECK(support::throws<std::invalid_argument>(
      [&] { (void)cursiv::pathToFileUri(""); }));
}

void uri_suffixes_are_not_file_names() {
  if constexpr (!kWindowsPaths) {
    CHECK(cursiv::fileUriToPath("file:///a.ws?rev=2#name") == "/a.ws");
    CHECK(cursiv::fileUriToPath("file:///a%3Frev%23name.ws") ==
          "/a?rev#name.ws");
  }
  const std::string canonical = cursiv::normalizeUri("file:///a.ws?rev=2#name");
  CHECK(canonical == "file:///a.ws?rev%3D2#name");
  CHECK(cursiv::uriExtension(canonical) == ".ws");
  CHECK(!cursiv::equalsUri("file:///a.ws?rev=1", "file:///a.ws?rev=2"));
  CHECK(cursiv::containsUri("http://host?query", "http://host/child"));
}

void a_path_makes_a_uri_and_back() {
  if constexpr (kWindowsPaths) {
    // A rooted path with no drive sits on the current one, unknown here. The
    // drive letter is spelled as `normalizeUri` spells it.
    CHECK(cursiv::pathToFileUri("C:\\a\\b.txt") == "file:///c%3A/a/b.txt");
    CHECK(cursiv::fileUriToPath("file:///c%3A/a/b.txt").value() ==
          "c:\\a\\b.txt");
    CHECK(cursiv::normalizeUri("file:///w/a.ws") == "file:///w/a.ws");
    // A share: the host stands first, and its drive-like name is no drive.
    CHECK(cursiv::fileUriToPath("file://server/share/a.ws").value() ==
          "\\\\server\\share\\a.ws");
    CHECK(cursiv::fileUriToPath("file://server/C:/a").value() ==
          "\\\\server\\C:\\a");
    CHECK(cursiv::fileUriToPath("file://wsl.localhost/Ubuntu/a").value() ==
          "\\\\wsl.localhost\\Ubuntu\\a");
    CHECK(cursiv::pathToFileUri("\\\\Server\\share\\a b") ==
          "file://server/share/a%20b");
    // `localhost` is a host like any other.
    CHECK(cursiv::pathToFileUri("\\\\localhost\\share\\a") ==
          "file://localhost/share/a");
    CHECK(cursiv::fileUriToPath("file://localhost/share/a").value() ==
          "\\\\localhost\\share\\a");
    CHECK(cursiv::fileUriToPath("file://localhost/c:/a").value() ==
          "\\\\localhost\\c:\\a");
    CHECK(!cursiv::fileUriToPath("file://server").has_value());
    // An escaped NUL in a share's host would end the path it stands in.
    CHECK(!cursiv::fileUriToPath("file://ser%00ver/share/a").has_value());
  } else {
    CHECK(cursiv::pathToFileUri("/a/b/c.txt") == "file:///a/b/c.txt");
    CHECK(cursiv::fileUriToPath("file:///a/b/c.txt").value() == "/a/b/c.txt");
    // A host names a share, `localhost` like any other: no local file.
    CHECK(!cursiv::fileUriToPath("file://localhost/a").has_value());
    CHECK(!cursiv::fileUriToPath("file://other-host/a").has_value());
    // A drive letter keeps its root, and one spelling: a WASI runner on Windows
    // preopens each drive under that name.
    CHECK(cursiv::fileUriToPath("file:///C%3A/a").value() == "/c:/a");
    CHECK(cursiv::pathToFileUri("/C:/a") == "file:///c%3A/a");
    // A path is resolved, which a URI is not.
    CHECK(cursiv::pathToFileUri("/a/./b/../c") == "file:///a/c");
    CHECK(cursiv::pathToFileUri("/a//b") == "file:///a/b");
    CHECK(cursiv::pathToFileUri("/a/./b") == "file:///a/b");
    CHECK(cursiv::pathToFileUri("/a/../b") == "file:///b");
    CHECK(cursiv::pathToFileUri("/a/.") == "file:///a/");
    CHECK(cursiv::pathToFileUri("/a/b/..") == "file:///a/");
    CHECK(cursiv::pathToFileUri("/a/b/") == "file:///a/b/");
    CHECK(cursiv::pathToFileUri("/a/.b/..c") == "file:///a/.b/..c");
    CHECK(cursiv::pathToFileUri("a") ==
          cursiv::pathToFileUri(
              (std::filesystem::current_path() / "a").string()));
  }
  CHECK(!cursiv::fileUriToPath("http://x/a").has_value());
}

// A byte outside the unreserved set travels percent-encoded, and comes back.
void what_is_escaped_comes_back() {
  if constexpr (kWindowsPaths) {
    const std::string uri = cursiv::pathToFileUri("C:\\a\\b c\\d%e");
    CHECK(uri == "file:///c%3A/a/b%20c/d%25e");
    CHECK(cursiv::fileUriToPath(uri).value() == "c:\\a\\b c\\d%e");
  } else {
    const std::string uri = cursiv::pathToFileUri("/a/b c/d%e");
    CHECK(uri == "file:///a/b%20c/d%25e");
    CHECK(cursiv::fileUriToPath(uri).value() == "/a/b c/d%e");
    // A UTF-8 byte is never unreserved, whatever the locale says.
    CHECK(cursiv::pathToFileUri("/\xC3\xA9") == "file:///%C3%A9");
    CHECK(cursiv::fileUriToPath("file:///%C3%A9").value() == "/\xC3\xA9");
    // A colon is not unreserved in a path: it travels escaped.
    CHECK(cursiv::pathToFileUri("/a:b") == "file:///a%3Ab");
    CHECK(cursiv::fileUriToPath("file:///a%3Ab").value() == "/a:b");
  }
}

// Each URI and the one spelling it has, whatever the host.
void a_uri_has_one_spelling() {
  const std::pair<std::string_view, std::string_view> spelled[] = {
      {R"(file:///c%3A/Users/me/a.dsl)", R"(file:///c%3A/Users/me/a.dsl)"},
      {R"(file:///C:/Users/me/a.dsl)", R"(file:///c%3A/Users/me/a.dsl)"},
      {R"(file:///C%3a/x)", R"(file:///c%3A/x)"},
      {R"(file:///home/me/My%20File.dsl)", R"(file:///home/me/My%20File.dsl)"},
      {R"(file:///caf%C3%A9.dsl)", R"(file:///caf%C3%A9.dsl)"},
      {R"(file:///a+b/c%2Bd)", R"(file:///a%2Bb/c%2Bd)"},
      {R"(file:///a%2Fb)", R"(file:///a/b)"},
      {R"(file:///a%23b)", R"(file:///a%23b)"},
      {R"(file:///a%3Fb)", R"(file:///a%3Fb)"},
      {R"(file:///a%25b)", R"(file:///a%25b)"},
      {R"(file:///!$&'()*,;=@[])",
       R"(file:///%21%24%26%27%28%29%2A%2C%3B%3D%40%5B%5D)"},
      {R"(file:///a b)", R"(file:///a%20b)"},
      {R"(file:///a/b?x=1)", R"(file:///a/b?x%3D1)"},
      {R"(file:///a/b?a/b)", R"(file:///a/b?a%2Fb)"},
      {R"(file:///a/b#a/b)", R"(file:///a/b#a%2Fb)"},
      {R"(file:///a/b?)", R"(file:///a/b)"},
      {R"(file:///a/b#)", R"(file:///a/b)"},
      {R"(file://server/a/b)", R"(file://server/a/b)"},
      {R"(file://Host/a/b)", R"(file://host/a/b)"},
      {R"(file://wsl.localhost/a/b)", R"(file://wsl.localhost/a/b)"},
      {R"(file://localhost/a/b)", R"(file://localhost/a/b)"},
      {R"(file://LocalHost/C:/x)", R"(file://localhost/c%3A/x)"},
      {R"(file://local%68ost/a)", R"(file://localhost/a)"},
      {R"(file://server/C:/Users/me/a.dsl)",
       R"(file://server/c%3A/Users/me/a.dsl)"},
      {R"(http://Host/a/b)", R"(http://host/a/b)"},
      {R"(http://localhost/a/b)", R"(http://localhost/a/b)"},
      {R"(http://User:Pw@Host:80/a/b)", R"(http://User:Pw@host:80/a/b)"},
      {R"(http://User@Host/a/b)", R"(http://User@host/a/b)"},
      {R"(http://[::1]:8080/a/b)", R"(http://[::1]:8080/a/b)"},
      {R"(http://[::1]/a/b)", R"(http://[::1]/a/b)"},
      {R"(http://[FE80::1%2541]/a)", R"(http://[fe80::1%2541]/a)"},
      {R"(http://[fe80::1%25en1]:8080/a)", R"(http://[fe80::1%25en1]:8080/a)"},
      {R"(http://a%3Ab/a)", R"(http://a%3Ab/a)"},
      {R"(http://a%5Bb%5D:80/a)", R"(http://a%5Bb%5D:80/a)"},
      {R"(http://a%40b@c/a/b)", R"(http://a%40b@c/a/b)"},
      {R"(https://alice:p%40ss@EXAMPLE.com/a)",
       R"(https://alice:p%40ss@example.com/a)"},
      {R"(https://alice:p%3Ass@host/a)", R"(https://alice:p%3Ass@host/a)"},
      {R"(https://alice:p:ss@host/a)", R"(https://alice:p%3Ass@host/a)"},
      {R"(https://al%3Aice:pw@host/a)", R"(https://al%3Aice:pw@host/a)"},
      {R"(vscode-remote://wsl%2Bubuntu/a/b)",
       R"(vscode-remote://wsl%2Bubuntu/a/b)"},
      {R"(untitled:Untitled-1)", R"(untitled:Untitled-1)"},
      {R"(untitled:C:/x)", R"(untitled:c%3A/x)"},
      {R"(mem:///a b)", R"(mem:/a%20b)"},
      {R"(mem:/w//a.ws)", R"(mem:/w//a.ws)"},
      {R"(mem://Host//a.ws)", R"(mem://host//a.ws)"},
  };
  for (const auto& [uri, canonical] : spelled) {
    CHECK(cursiv::normalizeUri(uri) == canonical);
    if (cursiv::normalizeUri(uri) != canonical)
      std::printf("%.*s\n", static_cast<int>(uri.size()), uri.data());
    // Read again, it does not move.
    CHECK(cursiv::normalizeUri(canonical) == canonical);
  }
  // Text, not a path: what `..` names is for the file system to say.
  CHECK(cursiv::normalizeUri("file:///a/./b/../c") == "file:///a/./b/../c");
  for (const auto uri : {"mem:////Foo/file.ws", "mem:/%2FExample/a.ws",
                         "mem:%2f%2FExample/a.ws", "file:////Foo/file.ws"})
    CHECK(support::throws<std::invalid_argument>(
        [&] { (void)cursiv::normalizeUri(uri); }));
}

// One file, one key.
void one_file_normalizes_to_one_string() {
  CHECK(cursiv::equalsUri("file:///a/b c", "file:///a/b%20c"));
  CHECK(!cursiv::equalsUri("file:///a/b", "file:///a/c"));
  // `localhost` is a host like any other: on Windows it may name a share.
  CHECK(!cursiv::equalsUri("file://localhost/a/b", "file:///a/b"));
  CHECK(!cursiv::containsUri("file:///a", "file://localhost/a/b"));
  // Not a file URI: left alone, and still comparable.
  CHECK(cursiv::normalizeUri("http://x/a") == "http://x/a");
  CHECK(cursiv::equalsUri("http://x/a", "http://x/a"));
  // ...but for its scheme, which has no case (RFC 3986): one spelling, the
  // lower one, which is how a client's URI already arrives. The path keeps its
  // case, and a colon after a `/` is no scheme.
  CHECK(cursiv::normalizeUri("MEM:///A.ws") == "mem:/A.ws");
  CHECK(cursiv::equalsUri("MEM:///A.ws", "mem:///A.ws"));
  CHECK(!cursiv::equalsUri("mem:///A.ws", "mem:///a.ws"));
  CHECK(cursiv::normalizeUri("dir/A:b.ws") == "dir/A:b.ws");
}

// Segment by segment: `/a/bc` does not live under `/a/b`.
void containment_counts_segments() {
  CHECK(cursiv::containsUri("file:///a", "file:///a/b/c"));
  CHECK(cursiv::containsUri("file:///a", "file:///a"));
  CHECK(!cursiv::containsUri("file:///a/b", "file:///a/bc"));
  CHECK(!cursiv::containsUri("file:///a/b/c", "file:///a/b"));
  CHECK(cursiv::containsUri("file:///a/", "file:///a/b"));
  // Any scheme, on its path -- but one scheme and one authority.
  CHECK(cursiv::containsUri("http://x/a", "http://x/a/b"));
  CHECK(!cursiv::containsUri("http://x/a", "https://x/a/b"));
  CHECK(!cursiv::containsUri("http://x/a", "http://y/a/b"));
}

void a_relative_path_walks_back_up() {
  CHECK(cursiv::relativeUri("file:///a/b", "file:///a/b/c") == "c");
  CHECK(cursiv::relativeUri("file:///a/b/c", "file:///a/d") == "../../d");
  CHECK(cursiv::relativeUri("mem:///w/a", "mem:///w/b/c") == "../b/c");
  CHECK(cursiv::relativeUri("file:///a/b", "file:///a/b").empty());
  CHECK(cursiv::relativeUri("dir/a:one.ws", "dir/b:two.ws") == "../b:two.ws");
  // The answer is a decoded path; another drive, scheme or host gives the
  // absolute target.
  CHECK(cursiv::relativeUri("file:///a/b%20c", "file:///a/d%20e") == "../d e");
  CHECK(cursiv::relativeUri("file:///c%3A/a", "file:///C:/a/b") == "b");
  CHECK(cursiv::relativeUri("file:///c%3A/a", "file:///d%3A/b%20c") ==
        "d:/b c");
  CHECK(cursiv::relativeUri("http://x/a", "file:///a/b") == "file:///a/b");
  CHECK(cursiv::relativeUri("//first.host/a", "//second.host/b") ==
        "//second.host/b");
}

void a_name_is_what_follows_the_last_separator() {
  CHECK(cursiv::uriFileName("file:///a/b.ws?x#y") == "b.ws");
  CHECK(cursiv::uriFileName("file:///a/") == "a");
  CHECK(cursiv::uriExtension("file:///a/b.WS") == ".ws");
  CHECK(cursiv::uriExtension("file:///a.dir/b").empty());
  CHECK(cursiv::uriExtension("file:///a/b").empty());
}

void names_and_extensions_follow_the_uri_path() {
  struct Example {
    std::string_view uri;
    std::string_view name;
    std::string_view extension;
  };
  const Example examples[] = {
      {"untitled:Makefile", "Makefile", ""},
      {"untitled:Makefile?other.ws#name", "Makefile", ""},
      {"mem://my.host", "", ""},
      {"mem://my.host?other.ws#name", "", ""},
      {"file://my.host", "", ""},
      {"//my.host", "", ""},
      {"//my.host:9000/a.ws?other#name", "a.ws", ".ws"},
      {"dir/a:b.ws", "a:b.ws", ".ws"},
      {":", ":", ""},
      {":name.ws", ":name.ws", ".ws"},
      {"mem:foo///", "foo", ""},
      {"file:///a/", "a", ""},
      {"mem:///a.ws///", "a.ws", ".ws"},
      {"file:///", "", ""},
      {"mem:///", "", ""},
      {"mem:///a/.env", ".env", ""},
      {"mem:///a/.", ".", ""},
      {"mem:///a/..", "..", ""},
      {"mem:///a/.env.ws", ".env.ws", ".ws"},
      {"mem:///a/..env", "..env", ".env"},
      {"mem:///a/...", "...", "."},
      {"mem:///a/name.", "name.", "."},
      {"mem:///a/name.WS", "name.WS", ".ws"},
      {"mem:///a%2Fb%2Ews%2F", "b.ws", ".ws"},
      {"mem:///a%3Ab.ws", "a:b.ws", ".ws"},
      {"mem:///a/b%3Fc.ws?other#name", "b?c.ws", ".ws"},
  };
  for (const Example& example : examples) {
    CHECK(cursiv::uriFileName(example.uri) == example.name);
    CHECK(cursiv::uriExtension(example.uri) == example.extension);
  }
}

void an_extension_gets_its_leading_dot() {
  CHECK(cursiv::normalizeExtension("calc") == ".calc");
  CHECK(cursiv::normalizeExtension(".calc") == ".calc");
  CHECK(cursiv::normalizeExtension("").empty());
}

}  // namespace

// A Windows drive letter is a syntactic fact of the URI: the three spellings
// a client may send map to one, whatever platform the server runs on.
void a_drive_letter_normalizes_on_any_host() {
  const std::string canonical = cursiv::normalizeUri("file:///c:/w/a.ws");
  CHECK(cursiv::normalizeUri("file:///C:/w/a.ws") == canonical);
  CHECK(cursiv::normalizeUri("file:///c%3A/w/a.ws") == canonical);
  CHECK(canonical.starts_with("file:///c%3A/"));
  // Any first segment `<letter>:` is a drive: the letter is lowered and the
  // colon escaped, on every host.
  CHECK(cursiv::normalizeUri("file:///X:foo/bar") == "file:///x%3Afoo/bar");
}

int main() {
  the_scheme_is_recognized_whatever_its_case();
  a_single_slash_names_the_same_file();
  an_escape_does_not_hide_an_extension();
  a_host_is_lower_case();
  an_empty_path_names_no_file();
  a_path_makes_a_uri_and_back();
  uri_suffixes_are_not_file_names();
  what_is_escaped_comes_back();
  a_uri_has_one_spelling();
  one_file_normalizes_to_one_string();
  containment_counts_segments();
  a_relative_path_walks_back_up();
  an_extension_gets_its_leading_dot();
  a_name_is_what_follows_the_last_separator();
  names_and_extensions_follow_the_uri_path();
  a_drive_letter_normalizes_on_any_host();
  return cursiv::test::report("UriUtils_test");
}
