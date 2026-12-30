cursiv_test(LanguageBench_test bench/LanguageBench_test.cpp cursiv::bench wsLsp)

cursiv_test(CliUtils_test cli/CliUtils_test.cpp cursiv::cli cursiv::lsp wsCore)
target_compile_definitions(CliUtils_test PRIVATE
    CURSIV_TEST_SCRATCH_DIR="${CMAKE_CURRENT_BINARY_DIR}")

# The tests of a core source on its own.
foreach(_test
    Version
    documentation/DocComment
    execution/TaskQueue
    execution/TaskScheduler
    grammar/GrammarUtils
    grammar/expr
    observability/StderrObservabilitySink
    references/ImportedNames
    rpc/ActiveRequests
    rpc/ByteStream
    rpc/RequestError
    syntax-tree/BlockArena
    syntax-tree/Cst
    syntax-tree/ReferenceResolution
    text/scalar_at
    utils/CaseFold
    utils/ConcurrentTable
    utils/FunctionRef
    utils/JsonParser
    utils/JsonValue
    utils/JsonWriter
    utils/LazyIndex
    utils/Nearest
    utils/SimpleCache
    utils/typelist
    utils/UriUtils
    validation/Diagnostic
    validation/ValidationAcceptor
    workspace/DefaultWorkspaceLock
    workspace/Document
    workspace/EmptyFileSystemProvider
    workspace/MemoryFileSystemProvider
    workspace/TextDocument)
  get_filename_component(_name ${_test} NAME)
  cursiv_test(${_name}_test core/${_test}_test.cpp)
endforeach()
target_compile_options(typelist_test PRIVATE -ftemplate-depth=100)
set_tests_properties(ReferenceResolution_test PROPERTIES TIMEOUT 30 PROCESSORS 4)

cursiv_test(GrammarSource_test core/grammar/GrammarSource_test.cpp cursiv::gen)
cursiv_test(Grammar_test core/grammar/Grammar_test.cpp cursiv::gen docswideGenerated duallrGenerated)
cursiv_test(GrammarSpec_test core/grammar/GrammarSpec_test.cpp cursiv::lsp cursiv::gen
    spellplainGenerated spelldashedGenerated)
cursiv_test(EmbeddedNul_integration_test core/grammar/EmbeddedNul_integration_test.cpp cursiv::lsp
    sentblobGenerated sentfreeGenerated sentwordGenerated)
cursiv_test(DerivedGrammar_integration_test core/grammar/DerivedGrammar_integration_test.cpp
    derivebaseGenerated derivedialectGenerated deriveruleGenerated derivetextdialectGenerated)
cursiv_grammar(docswide grammars/WideDocsGrammar.hpp tdocs::G)
cursiv_grammar(derivebase core/grammar/DerivedGrammar.hpp tderive::Base)
cursiv_grammar(derivedialect core/grammar/DerivedGrammar.hpp tderive::Dialect BASE derivebase)
cursiv_grammar(deriverule core/grammar/DerivedGrammar.hpp tderive::RuleDialect BASE derivebase)
cursiv_grammar(derivetextdialect core/grammar/DerivedGrammar.hpp ttext::Dialect)

cursiv_grammar(duallr core/syntax-tree/DualGrammar.hpp tdual::D2)
# Replaces the global allocator, which the thread sanitizer's runtime also
# defines: the two do not link.
if(NOT CMAKE_CXX_FLAGS MATCHES "sanitize=thread")
  cursiv_test(AllocationFailure_integration_test core/AllocationFailure_integration_test.cpp wsCore
      convGenerated conformancelrGenerated)
  cursiv_timeout(AllocationFailure_integration_test 30)
  cursiv_own_allocator(AllocationFailure_integration_test)
endif()

cursiv_grammar(conv core/syntax-tree/ConvertGrammars.hpp tconv::G)
cursiv_grammar(smalllanguages grammars/SmallLanguagesGrammar.hpp tsmall::G)
cursiv_test(SmallGrammars_integration_test grammars/SmallGrammars_integration_test.cpp
    smalllanguagesGenerated)
cursiv_grammar(indent grammars/IndentGrammar.hpp tindent::G)
cursiv_grammar(indentfolded grammars/IndentGrammar.hpp tindent::folded::Cases)
cursiv_grammar(indentcarried grammars/IndentGrammar.hpp tindent::carried::G)
cursiv_grammar(indentrepaired grammars/IndentGrammar.hpp tindent::repaired::G)
cursiv_grammar(indentimplied grammars/IndentGrammar.hpp tindent::synthetic::Cases)
cursiv_test(Indent_integration_test grammars/Indent_integration_test.cpp
    indentGenerated
    indentfoldedGenerated
    indentcarriedGenerated
    indentrepairedGenerated
    indentimpliedGenerated)
# A namespace holding its own `cursiv` and `std`: generated code must name both
# from the global scope.
cursiv_grammar(shadowlr grammars/ShadowedNamespaceGrammars.hpp
    tshadow::cursiv::std::Base)
cursiv_grammar(sentblob core/grammar/SentinelGrammars.hpp tsent::Blob)
cursiv_grammar(sentword core/grammar/SentinelGrammars.hpp tsent::Word)
cursiv_grammar(sentfree core/grammar/SentinelGrammars.hpp tsent::Free)
cursiv_grammar(spellplain core/grammar/SpellingGrammars.hpp tspell::Plain)
cursiv_grammar(spelldashed core/grammar/SpellingGrammars.hpp tspell::Dashed)
cursiv_grammar(cstlex core/syntax-tree/CstNodeGrammars.hpp tcstn::LexG)
cursiv_grammar(cstinfix core/syntax-tree/CstNodeGrammars.hpp tcstn::InfixG)

cursiv_grammar(abbare core/syntax-tree/AstBuilderGrammars.hpp tab::bare::G)
cursiv_grammar(aball core/syntax-tree/AstBuilderGrammars.hpp tab::All)
cursiv_test(AstBuilder_test engine/ast/AstBuilder_test.cpp cursiv::lsp
    aballGenerated abbareGenerated duallrGenerated)
cursiv_test(AstNode_test core/syntax-tree/AstNode_test.cpp cursiv::lsp cstlexGenerated)
cursiv_test(Conversion_test core/grammar/Conversion_test.cpp cursiv::lsp aballGenerated convGenerated)
cursiv_test(CstNode_test core/syntax-tree/CstNode_test.cpp cursiv::lsp cstinfixGenerated cstlexGenerated)
cursiv_test(CstUtils_test core/syntax-tree/CstUtils_test.cpp cursiv::lsp cstinfixGenerated duallrGenerated)
cursiv_test(DefaultAstReflection_test core/syntax-tree/DefaultAstReflection_test.cpp duallrGenerated)
