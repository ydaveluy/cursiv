# Nested documents with objects, arrays and four scalars, for completion and
# colouring.
cursiv_grammar(docg doc/DocGrammar.hpp fdoc::DocG EXTENSIONS .doc)

# One name for a group: the fixture whose column binds to several FROM items.
cursiv_grammar(multiref multiref/MultiRefGrammar.hpp fmulti::MultiG EXTENSIONS .mref)

# The fixture language most tests use: names, cross-references, containers and
# a scope, so every service has something to answer.
cursiv_grammar(ws workspace/core/WorkspaceGrammar.hpp ws::Workspace EXTENSIONS .ws)

file(GLOB_RECURSE _ws_core CONFIGURE_DEPENDS
    ${CMAKE_CURRENT_SOURCE_DIR}/languages/workspace/core/*.cpp)
add_library(wsCore ${_ws_core})
target_link_libraries(wsCore PUBLIC wsGenerated)

file(GLOB_RECURSE _ws_lsp CONFIGURE_DEPENDS
    ${CMAKE_CURRENT_SOURCE_DIR}/languages/workspace/lsp/*.cpp)
add_library(wsLsp ${_ws_lsp})
target_link_libraries(wsLsp PUBLIC wsCore cursiv::lsp)

# A service holds a type-erased `Parser&`; a text is translated before it is
# lexed.
cursiv_grammar(translatelr core/parser/TranslationGrammar.hpp ttrans::Base)
cursiv_test(SourceTranslation_test core/syntax-tree/SourceTranslation_test.cpp cursiv::lsp translatelrGenerated)
cursiv_test(TextBuilder_test core/text/TextBuilder_test.cpp translatelrGenerated)

cursiv_test(EmptyScopeComputation_test core/references/EmptyScopeComputation_test.cpp
    cursiv::lsp wsCore)

# The tests of a core source that need only the workspace language.
foreach(_test
    documentation/DefaultDocumentationProvider
    parser/Parser
    references/DefaultNameProvider
    references/DefaultScopeComputation
    references/DefaultScopeProvider
    services/CoreLanguage
    services/CoreServices
    services/DefaultServiceRegistry
    syntax-tree/ParseResult
    utils/DocumentCache
    utils/WorkspaceCache
    validation/DefaultDocumentValidator
    workspace/DefaultDocumentBuilder
    workspace/DefaultDocuments
    workspace/DefaultIndexManager
    workspace/DefaultWorkspaceManager
    workspace/LocalSymbols)
  get_filename_component(_name ${_test} NAME)
  cursiv_test(${_name}_test core/${_test}_test.cpp cursiv::lsp wsCore)
endforeach()

cursiv_grammar(comments core/documentation/CommentsGrammar.hpp tcomment::Comments)

cursiv_test(DefaultCommentProvider_test core/documentation/DefaultCommentProvider_test.cpp cursiv::lsp wsCore
    commentsGenerated)

cursiv_grammar(narrowedsite core/references/NarrowedSiteGrammar.hpp tns::NarrowedSite)
cursiv_grammar(sharedrecord core/references/SharedRecordGrammar.hpp tsr::SharedRecord)

cursiv_test(DefaultLinker_test core/references/DefaultLinker_test.cpp cursiv::lsp wsCore narrowedsiteGenerated)
cursiv_test(DefaultReferences_test core/references/DefaultReferences_test.cpp cursiv::lsp wsCore
    multirefGenerated narrowedsiteGenerated sharedrecordGenerated)

# These two also write files on disk.
foreach(_test DefaultDocumentFactory LocalFileSystemProvider)
  cursiv_test(${_test}_test core/workspace/${_test}_test.cpp cursiv::lsp wsCore)
  target_compile_definitions(${_test}_test PRIVATE
      CURSIV_TEST_SCRATCH_DIR="${CMAKE_CURRENT_BINARY_DIR}")
endforeach()
