# Command line

The command-line tool of a scaffolded project checks one file and can print
its syntax tree. Use it to validate files from a script:

```bash
mylang_cli [--dump] [--json] [--root <dir>] [--help] [--] <file>
```

| Option | Effect |
|---|---|
| `--dump` | Print the concrete syntax tree (CST) as text on stdout. |
| `--json` | Print the CST as JSON on stdout; takes precedence over `--dump`. |
| `--root <dir>`, `-r <dir>` | Load supported files from a workspace folder before validating the file. |
| `--help`, `-h` | List commands, file names and extensions. |
| `--` | End option parsing so the input file name can start with a dash. |

Diagnostics and the final `<file>: ok` or `<file>: not clean` line go to
stderr, so you can pipe the tree from stdout. Lines and columns are 1-based;
columns count bytes.

## Exit codes

| Code | Means |
|---|---|
| `0` | No error diagnostic (warnings allowed), or help was requested |
| `1` | At least one error diagnostic |
| `2` | Invalid arguments, unreadable path or unsupported file |
| `3` | An internal error or a failed write |

## Load a workspace

Without `--root`, only the named file is loaded. Pass the workspace folder when
references target declarations in other files:

```bash
./build/src/mylang_cli --root example example/hello.mylang
```

A subfolder that cannot be read is skipped, with a warning on stderr.

## Inspect the syntax tree

`--dump` prints one line per node, with its byte offsets. A node is named by
the AST class it built, otherwise by its terminal or data rule; a keyword or
punctuation mark shows only its text. For `example/hello.mylang`, the tree
starts with:

```text
Model [15..191)
  Person [15..27)
     [15..21) 'person'
    ID [22..27) 'Alice'
```

`hidden` comments between two tokens appear in the tree; `ignored` text does not.

`--json` prints the same tree for a script: `type` is the AST class, `element`
the terminal or data rule, `begin` and `end` the byte range, and `text` the
full text of a leaf.

## Customize the CLI

The scaffold's `src/cli.cpp` calls `runCli` with your language registration
function:

```cpp title="src/cli.cpp"
#include "cursiv/cli.hpp"
#include "cursiv/services/CoreLanguage.hpp"
#include "mylang/CoreServices.hpp"

constexpr auto kRegister =
    &cursiv::registerLanguage<mylang::MyLangCoreServices,
                               mylang::MyLangSharedCoreServices,
                               mylang::install_core_module>;

int main(int argc, char** argv) {
  return cursiv::runCli<mylang::MyLangSharedCoreServices>(argc, argv,
                                                         kRegister);
}
```

A registration function may install several languages; see
[Several languages](../recipes/multiple-languages.md).

To add a command, pass it to `runCli` after the registration function. `run`
is a function that receives the built document, the input path and the optional
destination, and returns the exit code:

```cpp
#include <iostream>

int generate(const cursiv::Document& document, std::string_view path,
             std::optional<std::string_view> destination) {
  cursiv::printDiagnostics(document, path, std::cerr);
  if (cursiv::hasErrorDiagnostics(document)) return cursiv::kDiagnostics;
  // Write the files into `destination`.
  return cursiv::kClean;
}

int main(int argc, char** argv) {
  return cursiv::runCli<mylang::MyLangSharedCoreServices>(
      argc, argv, kRegister,
      {{.name = "generate", .run = generate,
        .acceptsDestination = true, .loadSiblings = true}});
}
```

Run it with `mylang_cli generate -d out example/hello.mylang`. Without
`acceptsDestination`, the command has no `-d` option. With `loadSiblings`, it
loads the input file's folder, so references to other files there resolve
without `--root`.

A command that does not read one file can call `runCommand` from `main`: it
runs a function and returns the same exit codes.
