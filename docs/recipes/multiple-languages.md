# Several languages in one project

One workspace and one binary can serve several languages, with references
from one to the other. In the `requirements` example, `.req` files declare
requirements, `.tst` files declare tests, and a test names the requirement it
covers.

## Two generated languages

Generate each language with its own id, extension and TextMate file. They may
share one grammar header:

```cmake title="src/CMakeLists.txt"
cursiv_generate_language(ID         requirements-lang
    GRAMMAR    requirements/RequirementsGrammar.hpp
    NAMESPACE  req::Requirements
    EXTENSIONS .req
    TEXTMATE   ../vscode/syntaxes/requirements.tmLanguage.json)

cursiv_generate_language(ID         tests-lang
    GRAMMAR    requirements/RequirementsGrammar.hpp
    NAMESPACE  req::Tests
    EXTENSIONS .tst
    TEXTMATE   ../vscode/syntaxes/tests.tmLanguage.json)

file(GLOB_RECURSE _core CONFIGURE_DEPENDS
     ${CMAKE_CURRENT_SOURCE_DIR}/core/*.cpp)
add_library(requirementsCore ${_core})
target_link_libraries(requirementsCore
    PUBLIC requirements-langGenerated tests-langGenerated)
```

The header declares two grammar types, `req::Requirements` and `req::Tests`,
which can share AST types. Each generated language has its own parser.

## Register both languages

Define one installer per language and register both in the shared services:

```cpp title="src/core/requirements/CoreModule.cpp"
#include "cursiv/services/CoreLanguage.hpp"
#include "requirements/CoreModule.hpp"
#include "requirements/generated/Requirements/Module.hpp"
#include "requirements/generated/Tests/Module.hpp"

namespace req {

void install_requirements_core_module(RequirementsCoreServices& services) {
  req::generated::Requirements::installGeneratedModule(services);
}

void install_tests_core_module(RequirementsCoreServices& services) {
  req::generated::Tests::installGeneratedModule(services);
}

RequirementsCoreServices& register_requirements(
    cursiv::SharedCoreServices& shared) {
  return cursiv::registerLanguage<RequirementsCoreServices,
                                  RequirementsSharedCoreServices,
                                  install_requirements_core_module>(shared);
}

RequirementsCoreServices& register_tests(cursiv::SharedCoreServices& shared) {
  return cursiv::registerLanguage<RequirementsCoreServices,
                                  RequirementsSharedCoreServices,
                                  install_tests_core_module>(shared);
}

void register_core_services(cursiv::SharedCoreServices& shared) {
  register_requirements(shared);
  register_tests(shared);
}

}  // namespace req
```

Each call creates its own services. Register each language's checks in its
installer. The file extension selects the language: `a.req` selects Requirements
and `a.tst` selects Tests. The CLI's `--help` lists both:

```
$ requirements_cli --help
  this binary serves .req, .tst
```

## References across languages

A `reference<Requirement>` in a test can resolve to a requirement declared in
a `.req` document, when both are built in the same workspace. From the CLI,
pass `--root <dir>` to load the folder; a single-file run sees only that
file's declarations.

## One CLI, one server

The command line takes the function that registers both languages:

```cpp
#include "cursiv/cli.hpp"
#include "requirements/CoreModule.hpp"

int main(int argc, char** argv) {
  return cursiv::runCli<req::RequirementsSharedCoreServices>(
      argc, argv, &req::register_core_services);
}
```

In `LspModule.cpp`, `register_lsp_services` calls `registerLspLanguage` once per
language, the same way. One server process then serves both.

## Declare both languages to VS Code

In `vscode/package.json`, add the second language next to the first under
`activationEvents`, `languages` and `grammars`. Then list both ids in the
`documentSelector` of `vscode/src/extension.ts`, so that the editor sends the
files of both languages to the server. Do the same in `extension.web.ts`,
without `scheme`:

```ts
documentSelector: [
    { scheme: 'file', language: 'requirements-lang' },
    { scheme: 'untitled', language: 'requirements-lang' },
    { scheme: 'file', language: 'tests-lang' },
    { scheme: 'untitled', language: 'tests-lang' }
],
```
