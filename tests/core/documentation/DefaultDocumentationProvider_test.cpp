// The documentation a hover shows: the author's comment rendered to
// markdown, {@link} targets resolved to their declaration's name site, and
// the grammar's own prose on the element arm.

#include "cursiv/documentation/DefaultDocumentationProvider.hpp"

#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "cursiv/Check.hpp"
#include "cursiv/documentation/DocumentationProvider.hpp"
#include "cursiv/references/DefaultNameProvider.hpp"
#include "cursiv/references/DefaultScopeComputation.hpp"
#include "cursiv/services/CoreServices.hpp"
#include "cursiv/syntax-tree/CstNodeView.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/workspace/AstNodeDescription.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/DocumentBuilder.hpp"
#include "cursiv/workspace/DocumentFactory.hpp"
#include "cursiv/workspace/DocumentState.hpp"
#include "cursiv/workspace/Documents.hpp"
#include "cursiv/workspace/TextDocument.hpp"
#include "support/WorkspaceWorld.hpp"
#include "workspace/core/ast.hpp"

namespace {

struct World : support::CoreWorkspace {
  static const cursiv::AstNode& first(const cursiv::Document& document) {
    return *document.parseResult.valueAs<ws::ast::Workspace>()->elements.at(0);
  }

  // What the provider says of the first element.
  [[nodiscard]] std::optional<std::string> documentation(
      const cursiv::Document& document) const {
    return ws->documentationProvider->getDocumentation(first(document),
                                                       &document);
  }
};

void a_doc_comment_renders_to_markdown() {
  const World w;
  const auto* const doc =
      w.built("file:///w/a.ws", "/** The person. */\nentity Person { }\n");
  CHECK(w.documentation(*doc) == "The person.");
}

// A language words links and tags its own way, and looks a link's name up its
// own way, by overriding one hook each.
void the_provider_hooks_take_effect() {
  struct Reworded final : cursiv::DefaultDocumentationProvider {
    using DefaultDocumentationProvider::DefaultDocumentationProvider;
    std::optional<std::string> documentationLinkRenderer(
        const cursiv::AstNode&, const cursiv::Document&, std::string_view name,
        std::string_view, const cursiv::CancellationToken&) const override {
      return "<" + std::string(name) + ">";
    }
    std::optional<std::string> documentationTagRenderer(
        const cursiv::AstNode&, const cursiv::Document&, std::string_view name,
        std::string_view content, bool inlineTag) const override {
      // An inline `{@link}` is left to the link renderer.
      if (inlineTag) return std::nullopt;
      return "[" + std::string(name) + ":" + std::string(content) + "]";
    }
  };
  struct Looking final : cursiv::DefaultDocumentationProvider {
    using DefaultDocumentationProvider::DefaultDocumentationProvider;
    mutable int local = 0;
    mutable int global = 0;
    std::optional<cursiv::AstNodeDescription> findNameInLocalSymbols(
        const cursiv::AstNode& node, const cursiv::Document& document,
        std::string_view name) const override {
      ++local;
      return DefaultDocumentationProvider::findNameInLocalSymbols(
          node, document, name);
    }
    std::optional<cursiv::AstNodeDescription> findNameInGlobalScope(
        const cursiv::AstNode& node, const cursiv::Document& document,
        std::string_view name) const override {
      ++global;
      return DefaultDocumentationProvider::findNameInGlobalScope(node, document,
                                                                 name);
    }
  };
  const World w;
  w.built("file:///w/lib.ws", "datatype Remote\n");
  const auto* const doc =
      w.built("file:///w/b.ws",
              "/** See {@link Remote}.\n * @since two */\nentity Person { }\n");
  CHECK(Reworded(*w.ws).getDocumentation(World::first(*doc)) ==
        "See <Remote>.\n\n[since:two]");
  const Looking looking(*w.ws);
  (void)looking.getDocumentation(World::first(*doc));
  CHECK(looking.local == 1 && looking.global == 1);
}

// A comment that is not a documentation comment is nobody's documentation:
// never handed out raw.
void a_plain_block_is_nobodys_documentation() {
  const World w;
  const auto* const doc =
      w.built("file:///w/a.ws", "/* plain */\nentity Person { }\n");
  CHECK(!w.documentation(*doc));
}

void a_link_resolves_to_the_declaration() {
  const World w;
  const auto* const doc = w.built(
      "file:///w/a.ws",
      "/** See {@link String}. */\nentity Person { }\ndatatype String\n");
  CHECK(w.documentation(*doc) == "See [String](file:///w/a.ws#L3%2C10).");
}

// An unresolved link shows its target, not its display text, so a reader sees
// which name was meant.
void an_unresolved_link_is_its_target() {
  const World w;
  const auto* const doc =
      w.built("file:///w/a.ws",
              "/** See {@link Nope missing}. */\nentity Person { }\n");
  CHECK(w.documentation(*doc) == "See Nope.");
}

// So does a link to a symbol the language supplies without a node.
void a_link_to_a_symbol_without_a_node_is_its_target() {
  struct Builtins final : cursiv::DefaultScopeComputation {
    using DefaultScopeComputation::DefaultScopeComputation;
    [[nodiscard]] std::vector<cursiv::AstNodeDescription>
    collectExportedSymbols(const cursiv::Document& document,
                           const cursiv::CancellationToken&) const override {
      return {{.name = "Builtin",
               .type = &cursiv::kAstTypeTag<ws::ast::DataType>,
               .documentId = document.id}};
    }
  };
  const World w;
  w.ws->scopeComputation = std::make_unique<Builtins>(*w.ws);
  const auto* const doc = w.built(
      "file:///w/a.ws", "/** See {@link Builtin}. */\nentity Person { }\n");
  CHECK(w.documentation(*doc) == "See Builtin.");
}

void a_link_crosses_documents() {
  const World w;
  w.built("file:///w/lib.ws", "datatype Remote\n");
  const auto* const doc = w.built(
      "file:///w/b.ws", "/** See {@link Remote}. */\nentity Person { }\n");
  CHECK(w.documentation(*doc) == "See [Remote](file:///w/lib.ws#L1%2C10).");
}

void a_link_replaces_the_targets_fragment() {
  const World w;
  w.built("mem:///lib.ws?view=source#old", "datatype Remote\n");
  const auto* const doc =
      w.built("mem:///main.ws#current",
              "/** See {@link Remote}. */\nentity Person { }\n");
  CHECK(w.documentation(*doc) ==
        "See [Remote](mem:/lib.ws?view%3Dsource#L1%2C10).");
}

void a_link_uses_the_target_documents_language_id() {
  const World w;
  const auto target = w.shared.documentFactory->fromTextDocument(
      cursiv::TextDocument::create("file:///no-extension", "workspace", 1,
                                   "datatype Remote\n"),
      cursiv::kNoCancel);
  w.shared.documents->addDocument(target);
  cursiv::Document* const set[] = {target.get()};
  w.shared.documentBuilder->build(set, cursiv::kNoCancel);
  const auto* const doc = w.built(
      "file:///w/b.ws", "/** See {@link Remote}. */\nentity Person { }\n");
  CHECK(w.documentation(*doc) == "See [Remote](file:///no-extension#L1%2C10).");
}

// The language of the target says where its name stands, not the language of
// the comment.
void a_link_asks_the_targets_own_name_provider() {
  struct Whole final : cursiv::DefaultNameProvider {
    using DefaultNameProvider::DefaultNameProvider;
    cursiv::CstNodeView getNameNode(
        const cursiv::AstNode& node, const cursiv::Document* document,
        const cursiv::CancellationToken&) const override {
      return {&document->parseResult.cst(), node.cstNodeId};
    }
  };
  World w;
  support::add_language<cursiv::CoreServices>(
      w.shared, {"other", {".other"}, {}}, support::create_workspace_parser(),
      support::create_workspace_reflection(), [](cursiv::CoreServices& other) {
        other.nameProvider = std::make_unique<Whole>(other);
      });
  w.built("file:///w/lib.other", "datatype Remote\n");
  const auto* const doc = w.built(
      "file:///w/b.ws", "/** See {@link Remote}. */\nentity Person { }\n");
  CHECK(w.documentation(*doc) == "See [Remote](file:///w/lib.other#L1%2C1).");
}

// The same name declared locally and exported elsewhere: the local one wins.
void a_local_name_beats_a_global_one() {
  const World w;
  w.built("file:///w/lib.ws", "datatype Dup\n");
  const auto* const doc =
      w.built("file:///w/b.ws",
              "/** See {@link Dup}. */\nentity Person { }\ndatatype Dup\n");
  CHECK(w.documentation(*doc) == "See [Dup](file:///w/b.ws#L3%2C10).");
}

// Below ComputedScopes a link reads no local symbol: the builder may still be
// writing them.
void a_link_reads_no_local_symbol_below_computed_scopes() {
  const World w;
  auto* const doc =
      w.built("file:///w/b.ws",
              "/** See {@link Inner}. */\npackage p { datatype Inner }\n");
  doc->state = cursiv::DocumentState::ComputedScopes;
  CHECK(w.documentation(*doc) == "See [Inner](file:///w/b.ws#L2%2C22).");
  doc->state = cursiv::DocumentState::IndexedContent;
  CHECK(w.documentation(*doc) == "See Inner.");
}

// {@linkcode}: the label is code inside the link, styled before rendering.
void a_linkcode_keeps_its_backticks() {
  const World w;
  const auto* const doc = w.built(
      "file:///w/a.ws",
      "/** See {@linkcode String}. */\nentity Person { }\ndatatype String\n");
  CHECK(w.documentation(*doc) == "See [`String`](file:///w/a.ws#L3%2C10).");
}

// An empty documentation comment says nothing: no raw answer, no markdown.
void an_empty_doc_comment_says_nothing() {
  const World w;
  const auto* const doc =
      w.built("file:///w/a.ws", "/**/\nentity Person { }\n");
  CHECK(!w.documentation(*doc));
}

// A node without a CST record answers nothing, and one without a document
// answers nothing either.
void a_node_without_a_record_says_nothing() {
  const World w;
  const auto* const doc = w.built("file:///w/a.ws", "entity Person { }\n");
  ws::ast::Entity made;
  made.type = &cursiv::kAstTypeTag<ws::ast::Entity>;
  const cursiv::DocumentationProvider& docs = *w.ws->documentationProvider;
  CHECK(!docs.getDocumentation(made));
  CHECK(!docs.getDocumentation(made, doc));
}

// The node alone finds its document: the parameter is an accelerator.
void the_node_alone_finds_its_document() {
  const World w;
  const auto* const doc =
      w.built("file:///w/a.ws", "/** The person. */\nentity Person { }\n");
  CHECK(w.ws->documentationProvider->getDocumentation(World::first(*doc)) ==
        "The person.");
}

void a_tag_renders_with_its_marker() {
  const World w;
  const auto* const doc =
      w.built("file:///w/a.ws",
              "/** Old.\n * @deprecated use B */\nentity Person { }\n");
  CHECK(w.documentation(*doc) == "Old.\n\n*@deprecated* — use B");
}

}  // namespace

int main() {
  a_doc_comment_renders_to_markdown();
  the_provider_hooks_take_effect();
  a_plain_block_is_nobodys_documentation();
  a_link_resolves_to_the_declaration();
  an_unresolved_link_is_its_target();
  a_link_to_a_symbol_without_a_node_is_its_target();
  a_link_crosses_documents();
  a_link_replaces_the_targets_fragment();
  a_link_uses_the_target_documents_language_id();
  a_link_asks_the_targets_own_name_provider();
  a_local_name_beats_a_global_one();
  a_link_reads_no_local_symbol_below_computed_scopes();
  a_linkcode_keeps_its_backticks();
  an_empty_doc_comment_says_nothing();
  a_node_without_a_record_says_nothing();
  the_node_alone_finds_its_document();
  a_tag_renders_with_its_marker();
  return cursiv::test::report("DefaultDocumentationProvider_test");
}
