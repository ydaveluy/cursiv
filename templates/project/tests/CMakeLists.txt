# Parse the sample and check its syntax tree.
add_executable(@CURSIV_NEW_ID@_grammar_test grammar_test.cpp)
target_link_libraries(@CURSIV_NEW_ID@_grammar_test
    PRIVATE @CURSIV_NEW_ID@Core cursiv::test)
target_compile_definitions(@CURSIV_NEW_ID@_grammar_test PRIVATE
    CURSIV_SAMPLE="${PROJECT_SOURCE_DIR}/example/hello@CURSIV_NEW_EXT@")
add_test(NAME @CURSIV_NEW_ID@_grammar_test COMMAND @CURSIV_NEW_ID@_grammar_test)

# Run the CLI against the same sample.
if(TARGET @CURSIV_NEW_ID@_cli)
  add_test(NAME @CURSIV_NEW_ID@_cli_test COMMAND @CURSIV_NEW_ID@_cli
           ${PROJECT_SOURCE_DIR}/example/hello@CURSIV_NEW_EXT@)
  # The same, named from where the caller stands.
  add_test(NAME @CURSIV_NEW_ID@_cli_relative_test
           COMMAND @CURSIV_NEW_ID@_cli example/hello@CURSIV_NEW_EXT@
           WORKING_DIRECTORY ${PROJECT_SOURCE_DIR})
endif()
