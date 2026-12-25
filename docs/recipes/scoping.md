# Qualified names and scoping

A scope is the set of declarations a reference can resolve to. By default, a
node with a `name` member is visible inside the node that contains it, and
top-level declarations are visible in the whole workspace. This page shows how
to reach a declaration nested in a package, require imports, resolve the members
of a type and add a built-in library.

## Export the qualified name

To reach a declaration nested in a package from outside it, export it under its
qualified name:

```
package foo.bar {
  entity Thing { }
}

package other {
  entity Uses extends foo.bar.Thing { }
}
```

The reference must read a dotted name:
`assign<&ast::Entity::superType>(ref<QualifiedName>)`, with
`struct QualifiedName : rule<some(ref<ID>, lit<".">)> {};`.

Here `ast::Type` is the base class of `ast::Entity`, and
`ast::PackageDeclaration` is the package. Both have a `name`:

```cpp title="src/core/mylang/MyLangScopeComputation.hpp"
#pragma once

#include <string>
#include <vector>

#include "cursiv/references/DefaultScopeComputation.hpp"
#include "cursiv/workspace/AstNodeDescription.hpp"
#include "cursiv/workspace/Document.hpp"
#include "mylang/ast.hpp"

namespace mylang {

class MyLangScopeComputation final : public cursiv::DefaultScopeComputation {
 public:
  using DefaultScopeComputation::DefaultScopeComputation;

  std::vector<cursiv::AstNodeDescription> collectExportedSymbols(
      const cursiv::Document& document,
      const cursiv::CancellationToken& token) const override {
    std::vector<cursiv::AstNodeDescription> exported;
    for (cursiv::AstNode* const node : document.parseResult.nodes()) {
      cursiv::throwIfCancelled(token);
      const auto* const type = cursiv::ast_cast<ast::Type>(node);
      if (type == nullptr || type->name.empty()) continue;

      std::string name(type->name);
      const auto* package =
          cursiv::ast_cast<ast::PackageDeclaration>(node->parent);
      for (; package != nullptr;
           package = cursiv::ast_cast<ast::PackageDeclaration>(package->parent))
        name = std::string(package->name) + "." + name;

      exported.push_back(
          cursiv::describe(*node, document.keepText(name), document.id));
    }
    return exported;
  }
};

}  // namespace mylang
```

`document.keepText` keeps the computed name alive with the document. Bare names
still resolve inside their package. To also accept partially qualified names,
see `collectLocalSymbols` in the
[Domainmodel example](https://github.com/ydaveluy/cursiv/blob/main/examples/domainmodel/src/core/domainmodel/references/DomainModelScopeComputation.cpp).

Install the class in `install_core_module`, after the generated module:

```cpp title="src/core/mylang/CoreModule.cpp"
services.scopeComputation =
    std::make_unique<MyLangScopeComputation>(services);
```

From the command line, pass `--root <dir>` to load the other files.

## Import other files

To make the declarations of another file visible only after an import, filter
them in a scope provider. Here `Model::imports` holds `Import` nodes whose
`file` is a file name, such as `units.mylang`:

```cpp title="src/core/mylang/ImportScopeProvider.hpp"
#pragma once

#include <string>

#include "cursiv/references/DefaultScopeProvider.hpp"
#include "cursiv/services/SharedCoreServices.hpp"
#include "cursiv/utils/UriUtils.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/Documents.hpp"
#include "mylang/ast.hpp"

namespace mylang {

class ImportScopeProvider final : public cursiv::DefaultScopeProvider {
 public:
  using DefaultScopeProvider::DefaultScopeProvider;

 protected:
  bool isVisible(const cursiv::ReferenceInfo& reference,
                 const cursiv::AstNodeDescription& target) const override {
    const cursiv::Document* const document = reference.getDocument();
    if (document == nullptr || target.documentId == document->id) return true;
    const auto* const model = document->parseResult.valueAs<ast::Model>();
    if (model == nullptr) return false;
    const std::string file = cursiv::uriFileName(
        shared.documents->getDocumentUri(target.documentId));
    for (const ast::Import* const import : model->imports)
      if (import->file == file) return true;
    return false;
  }
};

}  // namespace mylang
```

Install it as `services.scopeProvider`. Completion then offers only the imported
names.

## Members

In `Person::name`, the names allowed after `::` depend on what `Person` resolves
to. Here `ast::Access` holds both references, `entity` and `member`. Override
the scope provider:

```cpp title="src/core/mylang/MemberScopeProvider.hpp"
#pragma once

#include "cursiv/references/DefaultScopeProvider.hpp"
#include "cursiv/workspace/Document.hpp"
#include "mylang/ast.hpp"

namespace mylang {

class MemberScopeProvider final : public cursiv::DefaultScopeProvider {
 public:
  using DefaultScopeProvider::DefaultScopeProvider;

 protected:
  // Accept only the fields of the entity named before `::`.
  bool isVisible(const cursiv::ReferenceInfo& reference,
                 const cursiv::AstNodeDescription& target) const override {
    const auto* const access =
        cursiv::ast_cast<ast::Access>(reference.container);
    if (access == nullptr || reference.propertyName() != "member") return true;
    return target.node->parent == access->entity.get();
  }

  // Look for them in that entity.
  bool visitGlobalScope(
      const cursiv::ReferenceInfo& reference, const cursiv::NameQuery& query,
      cursiv::FunctionRef<bool(const cursiv::AstNodeDescription&)> visitor)
      const override {
    const auto* const access =
        cursiv::ast_cast<ast::Access>(reference.container);
    if (access == nullptr || reference.propertyName() != "member")
      return DefaultScopeProvider::visitGlobalScope(reference, query, visitor);
    const ast::Entity* const owner = access->entity.get();
    if (owner == nullptr) return true;
    for (const auto& field :
         owner->getDocument()->localSymbols.forContainer(owner))
      if ((query.name.empty() || query.matches(field.name)) && !visitor(field))
        return false;
    return true;
  }
};

}  // namespace mylang
```

Install it as `services.scopeProvider`. A language has only one scope provider:
to also require imports, put both in the same class. If an entity can inherit
fields from other files, also
[relink the files behind it](../reference/services.md#document-lifecycle).

## Add a built-in library

To give every document some predefined declarations, load them from memory:

```cpp title="src/core/mylang/CoreServices.hpp"
#include "cursiv/workspace/DefaultWorkspaceManager.hpp"

struct LibraryWorkspaceManager final : cursiv::DefaultWorkspaceManager {
  using DefaultWorkspaceManager::DefaultWorkspaceManager;

 protected:
  void loadAdditionalDocuments(
      std::span<const cursiv::WorkspaceFolder>,
      cursiv::FunctionRef<void(std::string_view, std::string)> add) override {
    add("builtin:/library.mylang", "entity String { }\n");
  }
};

struct MyLangSharedCoreServices : virtual cursiv::SharedCoreServices {
  MyLangSharedCoreServices() {
    workspaceManager = std::make_unique<LibraryWorkspaceManager>(*this);
  }
};
```

An editor cannot read a `builtin:` address by itself. Serve it from the language
server, so that *Go to definition* opens the library:

```cpp title="src/lsp/mylang/LspServices.hpp"
#include "cursiv/content/DefaultTextDocumentContentProvider.hpp"

struct MyLangSharedServices : MyLangSharedCoreServices,
                              cursiv::SharedLspServices {
  MyLangSharedServices() {
    textDocumentContentProvider =
        std::make_unique<cursiv::DefaultTextDocumentContentProvider>(
            *this, std::vector<std::string>{"builtin"});
  }
};
```

The language server and the CLI load the library at startup. In a test or your
own program, call
`shared.workspaceManager->initializeWorkspace({}, cursiv::kNoCancel)` first. If
you filter imports as above, make `isVisible` accept this file too:
`if (file == "library.mylang") return true;`.

## Test it

With the test helpers from [Test your language](../learn/testing.md), mark the
declaration and the reference:

```cpp
#include "cursiv/ExpectedGoToDefinition.hpp"

ct::expectGoToDefinition(services,
    {.text = "package foo.bar { entity <|Thing|> { } }\n"
             "package other { entity U extends foo.bar.T<|>hing { } }\n"});
```
