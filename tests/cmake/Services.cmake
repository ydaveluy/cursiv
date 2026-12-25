# The caret against the table: a named keyword, a k=2 cell's two arms, and the
# state a repair leaves behind an unclosed construct.
cursiv_grammar(caret lsp/completion/CaretGrammar.hpp tcaret::Caret EXTENSIONS .caret)
# A word that spans lines, which a completion edit may not.
cursiv_grammar(block lsp/completion/BlockGrammar.hpp tblock::Block EXTENSIONS .block)
# Terminals of words beside the data rule reading the same words.
cursiv_grammar(wordslr lsp/completion/WordsGrammar.hpp twords::Suite)

cursiv_grammar(repairmsg core/validation/RepairMessageGrammar.hpp tmsg::MessageG)
cursiv_test(DefaultParserErrorMessageProvider_test core/parser/DefaultParserErrorMessageProvider_test.cpp
    repairmsgGenerated)

cursiv_test(McpServer_test mcp/McpServer_test.cpp cursiv::mcp)
cursiv_test(DefaultMcpService_test mcp/DefaultMcpService_test.cpp cursiv::lsp cursiv::mcp wsLsp
    wordslrGenerated caretGenerated)
target_compile_definitions(DefaultMcpService_test PRIVATE
    CURSIV_WORKSPACE_GENERATED="${CMAKE_CURRENT_BINARY_DIR}/generated-src/ws/generated/Workspace")
cursiv_test(LspMcpService_test lsp/mcp/LspMcpService_test.cpp cursiv::lsp cursiv::mcp wsLsp docgGenerated)

find_program(CURSIV_NODE node)
if(CURSIV_NODE AND NOT CMAKE_CROSSCOMPILING)
  add_test(NAME wasi_runner_test COMMAND ${CURSIV_NODE} --no-warnings --test
      ${CURSIV_SOURCE_ROOT}/tools/wasi-run.test.mjs)
  set_tests_properties(wasi_runner_test PROPERTIES TIMEOUT 300)
  # The example extensions are copies that may differ only by their names.
  add_test(NAME vscode_copies_test COMMAND ${CURSIV_NODE} --no-warnings --test
      ${CURSIV_SOURCE_ROOT}/tools/vscode-copies.test.mjs)
  # The session drivers' client, on servers that misbehave.
  add_test(NAME session_client_test COMMAND ${CURSIV_NODE} --no-warnings --test
      ${CURSIV_SOURCE_ROOT}/tools/session-client.test.mjs)
  set_tests_properties(session_client_test PROPERTIES TIMEOUT 60)
endif()
# The online demo's worker, on the servers it publishes.
if(CURSIV_NODE AND TARGET domainmodel_lsp AND CMAKE_SYSTEM_NAME STREQUAL "WASI")
  add_test(NAME demo_worker_test COMMAND ${CURSIV_NODE} --no-warnings
      ${CURSIV_SOURCE_ROOT}/tools/demo-worker.test.mjs
      $<TARGET_FILE:arithmetics_lsp> $<TARGET_FILE:domainmodel_lsp>
      $<TARGET_FILE:requirements_lsp> $<TARGET_FILE:statemachine_lsp>)
endif()
if(CURSIV_NODE AND TARGET domainmodel_lsp AND NOT CMAKE_CROSSCOMPILING)
  # The MCP stdio session discovers the server, lists its tools and reads a rule.
  add_test(NAME mcp_session COMMAND ${CURSIV_NODE}
      ${CURSIV_SOURCE_ROOT}/tools/mcp-session.mjs $<TARGET_FILE:domainmodel_lsp>
      --folder ${CURSIV_SOURCE_ROOT}/examples/domainmodel/example
      --call rule "{\"name\":\"Entity\",\"languageId\":\"domain-model\"}")
  set_tests_properties(mcp_session PROPERTIES TIMEOUT 60)
  # A request is answered after the notifications sent before it.
  add_test(NAME lsp_order_session COMMAND ${CURSIV_NODE}
      ${CURSIV_SOURCE_ROOT}/tools/lsp-order-session.mjs
      $<TARGET_FILE:domainmodel_lsp>
      ${CURSIV_SOURCE_ROOT}/examples/domainmodel/example)
  set_tests_properties(lsp_order_session PROPERTIES TIMEOUT 60)
  # The MCP tunnel reads an unsaved buffer over a real LSP session.
  add_test(NAME mcp_tunnel_session COMMAND ${CURSIV_NODE}
      ${CURSIV_SOURCE_ROOT}/tools/mcp-tunnel-session.mjs
      $<TARGET_FILE:domainmodel_lsp>
      ${CURSIV_SOURCE_ROOT}/examples/domainmodel/example)
  set_tests_properties(mcp_tunnel_session PROPERTIES TIMEOUT 60)
  # The LSP stdio session end to end: handshake, scan, an open document, the
  # requests, shutdown.
  add_test(NAME lsp_session COMMAND ${CURSIV_NODE}
      ${CURSIV_SOURCE_ROOT}/tools/lsp-session.mjs $<TARGET_FILE:domainmodel_lsp>
      ${CURSIV_SOURCE_ROOT}/examples/domainmodel/example/blog.dmodel
      --folder ${CURSIV_SOURCE_ROOT}/examples/domainmodel/example
      --semantic-tokens --folding)
  set_tests_properties(lsp_session PROPERTIES TIMEOUT 60)
endif()
# An MCP session that cannot write its answers, or read its input, fails
# instead of ending as a clean one does.
if(TARGET domainmodel_lsp AND NOT CMAKE_CROSSCOMPILING AND EXISTS /dev/full)
  add_test(NAME mcp_session_stream_failures COMMAND sh -c
      "printf '%s\\n' '{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"ping\"}' | \"$0\" --mcp --folder \"$1\" >/dev/full; test $? -eq 1 || exit 1; \"$0\" --mcp --folder \"$1\" </ >/dev/null; test $? -eq 1 || exit 1; \"$0\" --mcp --folder \"$1\" </dev/null"
      $<TARGET_FILE:domainmodel_lsp>
      ${CURSIV_SOURCE_ROOT}/examples/domainmodel/example)
  set_tests_properties(mcp_session_stream_failures PROPERTIES TIMEOUT 60)
endif()

# The editor services on the workspace language.
foreach(_test
    actions/DefaultCodeActionProvider
    completion/DefaultFuzzyMatcher
    content/DefaultTextDocumentContentProvider
    formatting/AbstractFormatter
    navigation/DefaultDocumentHighlightProvider
    navigation/DefaultReferencesProvider
    navigation/DefaultRenameProvider
    ranges/DefaultFoldingRangeProvider
    ranges/DefaultSelectionRangeProvider
    semantic/SignatureHelpProvider
    services/AbstractExecuteCommandHandler
    symbols/DefaultWorkspaceSymbolProvider
    workspace/DefaultConfigurationProvider
    workspace/DefaultNotebookDocuments
    workspace/LspDocumentBuilder)
  get_filename_component(_name ${_test} NAME)
  cursiv_test(${_name}_test lsp/${_test}_test.cpp cursiv::lsp wsLsp)
endforeach()

cursiv_test(DefaultDefinitionProvider_test lsp/navigation/DefaultDefinitionProvider_test.cpp
    cursiv::lsp wsLsp multirefGenerated)
cursiv_test(DefaultDocumentSymbolProvider_test lsp/symbols/DefaultDocumentSymbolProvider_test.cpp
    cursiv::lsp wsLsp convGenerated)
cursiv_test(DefaultHoverProvider_test lsp/hover/DefaultHoverProvider_test.cpp
    cursiv::lsp wsLsp duallrGenerated)
cursiv_test(GrammarSemanticTokenProvider_test lsp/semantic/GrammarSemanticTokenProvider_test.cpp
    cursiv::lsp wsLsp duallrGenerated)
cursiv_test(LspServices_test lsp/services/LspServices_test.cpp cursiv::lsp docgGenerated)

cursiv_test(Serialization_test lsp/protocol/Serialization_test.cpp cursiv::lsp)
cursiv_test(Connection_test lsp/runtime/Connection_test.cpp cursiv::lsp)
cursiv_test(LanguageServerRuntime_test lsp/runtime/LanguageServerRuntime_test.cpp cursiv::lsp wsLsp)
cursiv_timeout(LanguageServerRuntime_test 30)
# Redirects the process's own input and output, which WASI cannot.
if(NOT CMAKE_SYSTEM_NAME STREQUAL "WASI")
  cursiv_test(LanguageServerMain_test lsp/runtime/LanguageServerMain_test.cpp cursiv::lsp wsLsp)
  target_compile_definitions(LanguageServerMain_test PRIVATE
      CURSIV_TEST_SCRATCH_DIR="${CMAKE_CURRENT_BINARY_DIR}")
endif()

# Refuses one allocation by replacing the global allocator, which the thread
# sanitizer's runtime also defines: there, nothing is refused.
cursiv_test(DefaultLanguageServer_test
    "lsp/runtime/DefaultLanguageServer_test.cpp;support/RefusedAllocation.cpp" cursiv::lsp wsLsp)
if(NOT CMAKE_CXX_FLAGS MATCHES "sanitize=thread")
  cursiv_own_allocator(DefaultLanguageServer_test)
  target_compile_definitions(DefaultLanguageServer_test PRIVATE CURSIV_TEST_REFUSES_ALLOCATIONS)
endif()
cursiv_timeout(DefaultLanguageServer_test 30)

cursiv_test(DefaultCompletionProvider_test
    "lsp/completion/DefaultCompletionProvider_test.cpp;lsp/completion/CaretLane.cpp" cursiv::lsp wsLsp
    caretGenerated blockGenerated wordslrGenerated)
set_target_properties(DefaultCompletionProvider_test PROPERTIES UNITY_BUILD ON UNITY_BUILD_BATCH_SIZE 0)

# The public test helpers, exercised on the workspace fixture language.
foreach(_test
    AstAssertions
    Check
    CodeActionResult
    DecodedSemanticTokens
    Disposable
    ExpectDiagnosticOptions
    ExpectedCompletion
    ExpectedFindReferences
    ExpectedFoldings
    ExpectedGoToDefinition
    ExpectedHighlight
    ExpectedHover
    ExpectedRename
    ExpectedSelectionRanges
    ExpectedSymbols
    ExpectedWorkspaceSymbols
    ExpectFormatting
    ExpectFunction
    ParseHelper
    RangeUtils
    RecoveryLane
    ReplacedIndices
    TestHelpers_integration
    TestWorkspace
    ValidationHelper)
  cursiv_test(${_test}_test test/${_test}_test.cpp wsLsp)
endforeach()
target_compile_definitions(RecoveryLane_test PRIVATE
    CURSIV_TEST_SCRATCH_DIR="${CMAKE_CURRENT_BINARY_DIR}")
