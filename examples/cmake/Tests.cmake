# Declares the grammar, fuzz and recovery suites of a shipped language, and
# those named after it.
function(cursiv_example_tests name)
  foreach(_kind IN ITEMS grammar fuzz recovery ${ARGN})
    set(_target ${name}_${_kind}_test)
    add_executable(${_target} ${_kind}_test.cpp)
    target_compile_options(${_target} PRIVATE $<$<CONFIG:Release>:-O1>)
    target_link_libraries(${_target} PRIVATE ${name}Core cursiv::test)
    if(_kind STREQUAL "recovery")
      target_compile_definitions(${_target} PRIVATE
          CURSIV_RECOVERY_CORPUS="${CMAKE_CURRENT_SOURCE_DIR}/recovery")
    else()
      target_compile_definitions(${_target} PRIVATE
          CURSIV_EXAMPLE_DIR="${PROJECT_SOURCE_DIR}")
    endif()
    add_test(NAME ${_target} COMMAND ${_target})
  endforeach()
  # The grammar suite and those named can also use the language's editor
  # services and commands, and write files in the build directory.
  foreach(_kind IN ITEMS grammar ${ARGN})
    target_link_libraries(${name}_${_kind}_test PRIVATE cursiv::lsp ${name}Lsp
        ${name}Cli)
    target_compile_definitions(${name}_${_kind}_test PRIVATE
        CURSIV_TEST_SCRATCH_DIR="${CMAKE_CURRENT_BINARY_DIR}")
  endforeach()
endfunction()
