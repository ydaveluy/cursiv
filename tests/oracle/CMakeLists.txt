# Random grammars checked against an Earley parse: `rgram_write` draws one
# grammar per seed, the build generates its parser and its own test reads it
# document by document. The oracle reads the grammar alone, never a table.

add_library(rgramOracle STATIC RgramGrammar.cpp RgramCfg.cpp rgram_lane.cpp)
target_include_directories(rgramOracle PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)
target_link_libraries(rgramOracle PUBLIC cursiv::test)

add_executable(rgram_write rgram_write.cpp)
target_link_libraries(rgram_write PRIVATE rgramOracle)

set(CURSIV_RGRAM_SEED 1 CACHE STRING
    "The first seed of the long random-grammar run")
set(CURSIV_RGRAM_COUNT 0 CACHE STRING
    "How many grammars the long random-grammar run draws; zero, none")

# One seed: its header, its generator, the run that tolerates a refusal, and
# the test compiled against what that run left.
function(cursiv_rgram seed)
  set(id rgram${seed})
  set(root ${CMAKE_CURRENT_BINARY_DIR}/grammars)
  set(own ${root}/${id})
  add_custom_command(OUTPUT ${own}/Grammar.hpp
      COMMAND ${CMAKE_COMMAND} -E make_directory ${own}
      COMMAND rgram_write ${seed} ${own}/Grammar.hpp
      DEPENDS rgram_write
      COMMENT "${id}: drawing its grammar")
  add_custom_target(${id}_grammar DEPENDS ${own}/Grammar.hpp)
  cursiv_grammar_generator(${id} "${own}/Grammar.hpp" ${id}::G
                            ${id}::generated::G "" "" "" "${root}")
  add_dependencies(${id}_gen ${id}_grammar)
  add_custom_command(OUTPUT ${own}/generated.stamp
      COMMAND ${CMAKE_COMMAND} -DGEN=$<TARGET_FILE:${id}_gen>
              -DDIR=${own}/generated/G -DREFUSED=${own}/refused.txt
              -DSTAMP=${own}/generated.stamp
              -P ${CMAKE_CURRENT_SOURCE_DIR}/rgram_generate.cmake
      DEPENDS ${id}_gen ${CMAKE_CURRENT_SOURCE_DIR}/rgram_generate.cmake
      COMMENT "${id}: generating its parser")
  # The generated code and checker share one unit, empty of parser code when
  # the grammar was refused. Recompile it after every generator run.
  set(source "")
  foreach(unit Parser Explorer Repairer Transitions Ast Grammar Module)
    set(inc "${id}/generated/G/${unit}.cpp")
    string(APPEND source
        "#if __has_include(\"${inc}\")\n#include \"${inc}\"\n#endif\n")
  endforeach()
  string(APPEND source "#include \"${CMAKE_CURRENT_SOURCE_DIR}/rgram_check.cpp\"\n")
  file(CONFIGURE OUTPUT ${own}/check.cpp CONTENT "${source}")
  set_source_files_properties(${own}/check.cpp PROPERTIES
      OBJECT_DEPENDS ${own}/generated.stamp)
  add_executable(${id}_check ${own}/check.cpp)
  cursiv_msvc_parser_checks(${id}_check)
  # Match the other generated test parsers; keep the shared oracle optimized.
  target_compile_options(${id}_check PRIVATE
      $<$<AND:$<CONFIG:Release>,$<CXX_COMPILER_ID:GNU,Clang,AppleClang>>:-O0>
      $<$<CXX_COMPILER_ID:MSVC>:/O2>)
  target_include_directories(${id}_check PRIVATE ${root})
  target_compile_definitions(${id}_check PRIVATE
      RGRAM_SEED=${seed} RGRAM_NS=${id}
      RGRAM_MODULE="${id}/generated/G/Module.hpp"
      RGRAM_REFUSED="${own}/refused.txt")
  target_link_libraries(${id}_check PRIVATE rgramOracle cursiv::engine)
endfunction()

# One accepted seed per family and seeds that exposed disagreements with the oracle or CST invariants.
set(_rgram_fixed 107 169 189 242 296 164 126 223 6946 9176 27043192 27044714 28110057)
foreach(seed IN LISTS _rgram_fixed)
  cursiv_rgram(${seed})
  add_test(NAME rgram_${seed} COMMAND rgram${seed}_check)
  set_tests_properties(rgram_${seed} PROPERTIES LABELS rgram TIMEOUT 120)
endforeach()

# The fixed seeds' generators share one compilation, as the other test
# generators do; the long run stays out of these batches.
list(LENGTH _rgram_fixed _count)
math(EXPR _last_batch "(${_count} - 1) / 4")
foreach(index RANGE 0 ${_last_batch})
  math(EXPR first "${index} * 4")
  list(SUBLIST _rgram_fixed ${first} 4 batch)
  list(TRANSFORM batch PREPEND rgram)
  list(TRANSFORM batch APPEND _gen)
  _cursiv_generator_batch(rgram${index} ${batch})
endforeach()

# The long run, asked for at configure (`-DCURSIV_RGRAM_COUNT=<n>
# -DCURSIV_RGRAM_SEED=<first>`), built by `rgram-long` and run by
# `ctest -L rgram-long`: there a grammar the generator refuses passes, and one
# whose test checks nothing is skipped.
if(CURSIV_RGRAM_COUNT GREATER 0)
  add_custom_target(rgram-long)
  math(EXPR _last "${CURSIV_RGRAM_SEED} + ${CURSIV_RGRAM_COUNT} - 1")
  foreach(seed RANGE ${CURSIV_RGRAM_SEED} ${_last})
    if(NOT TARGET rgram${seed}_check)
      cursiv_rgram(${seed})
      set_target_properties(rgram${seed}_check PROPERTIES EXCLUDE_FROM_ALL ON)
    endif()
    add_dependencies(rgram-long rgram${seed}_check)
    add_test(NAME rgram_long_${seed} COMMAND rgram${seed}_check --may-refuse)
    set_tests_properties(rgram_long_${seed} PROPERTIES
        LABELS rgram-long TIMEOUT 120 SKIP_RETURN_CODE 77)
  endforeach()
endif()
