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

# One grammar: its header, its generator, the run that tolerates a refusal, and
# the test compiled against what that run left. `<seed>w` is the seed's grammar
# with words that overlap; every second draw of a family then runs `--lalr`.
function(cursiv_rgram name)
  set(id rgram${name})
  string(REPLACE "w" "" seed ${name})
  set(overlapping 0)
  set(mode "")
  if(NOT name STREQUAL seed)
    set(overlapping 1)
    math(EXPR draw "${seed} / 8 % 2")
    if(draw)
      set(mode --lalr)
    endif()
  endif()
  set(root ${CMAKE_CURRENT_BINARY_DIR}/grammars)
  set(own ${root}/${id})
  add_custom_command(OUTPUT ${own}/Grammar.hpp
      COMMAND ${CMAKE_COMMAND} -E make_directory ${own}
      COMMAND rgram_write ${name} ${own}/Grammar.hpp
      DEPENDS rgram_write
      COMMENT "${id}: drawing its grammar")
  add_custom_target(${id}_grammar DEPENDS ${own}/Grammar.hpp)
  cursiv_grammar_generator(${id} "${own}/Grammar.hpp" ${id}::G
                            ${id}::generated::G ${id} "" "" "${root}")
  add_dependencies(${id}_gen ${id}_grammar)
  add_custom_command(OUTPUT ${own}/generated.stamp
      COMMAND ${CMAKE_COMMAND} -DGEN=$<TARGET_FILE:${id}_gen> -DMODE=${mode}
              -DDIR=${own}/generated/G -DREFUSED=${own}/refused.txt
              -DSTAMP=${own}/generated.stamp
              -P ${CMAKE_CURRENT_SOURCE_DIR}/rgram_generate.cmake
      DEPENDS ${id}_gen ${CMAKE_CURRENT_SOURCE_DIR}/rgram_generate.cmake
      COMMENT "${id}: generating its parser")
  # The generated code and checker share one unit, empty of parser code when
  # the grammar was refused. Recompile it after every generator run.
  set(source "")
  foreach(unit Ast Parser Explorer Transitions Grammar Module)
    set(inc "${id}/generated/G/${unit}.cpp")
    string(APPEND source
        "#if __has_include(\"${inc}\")\n#include \"${inc}\"\n#endif\n")
  endforeach()
  string(APPEND source "#include \"${CMAKE_CURRENT_SOURCE_DIR}/rgram_check.cpp\"\n")
  file(CONFIGURE OUTPUT ${own}/check.cpp CONTENT "${source}")
  set_source_files_properties(${own}/check.cpp PROPERTIES
      OBJECT_DEPENDS ${own}/generated.stamp)
  add_executable(rgram_${name} ${own}/check.cpp)
  # Match the other generated test parsers; keep the shared oracle optimized.
  target_compile_options(rgram_${name} PRIVATE $<$<CONFIG:Release>:-O0>)
  target_include_directories(rgram_${name} PRIVATE ${root})
  target_compile_definitions(rgram_${name} PRIVATE
      RGRAM_SEED=${seed} RGRAM_OVERLAPPING=${overlapping} RGRAM_NS=${id}
      RGRAM_NAME="${name}"
      RGRAM_MODULE="${id}/generated/G/Module.hpp"
      RGRAM_REFUSED="${own}/refused.txt")
  target_link_libraries(rgram_${name} PRIVATE rgramOracle cursiv::engine)
endfunction()

# One seed per family and regressions for parser verdicts, trees and exploration.
set(_rgram_fixed 1187w 169 1149w 242 296 164 126 1031w 6946 27044714 28110057
                 28110000 28110065 28110498 28111269 28111445)
foreach(name IN LISTS _rgram_fixed)
  cursiv_rgram(${name})
  add_test(NAME rgram_${name} COMMAND rgram_${name})
  set_tests_properties(rgram_${name} PROPERTIES LABELS rgram TIMEOUT 120)
endforeach()

# Configure with `-DCURSIV_RGRAM_COUNT=<n> -DCURSIV_RGRAM_SEED=<first>`,
# build `rgram-long` and run `ctest -L rgram-long`, as fuzz.yml does every
# week. Refusals and tests with nothing to judge are skipped.
if(CURSIV_RGRAM_COUNT GREATER 0)
  add_custom_target(rgram-long)
  math(EXPR _last "${CURSIV_RGRAM_SEED} + ${CURSIV_RGRAM_COUNT} - 1")
  foreach(seed RANGE ${CURSIV_RGRAM_SEED} ${_last})
    foreach(name IN ITEMS ${seed} ${seed}w)
      if(NOT TARGET rgram_${name})
        cursiv_rgram(${name})
        set_target_properties(rgram_${name} PROPERTIES EXCLUDE_FROM_ALL ON)
      endif()
      add_dependencies(rgram-long rgram_${name})
      add_test(NAME rgram_long_${name} COMMAND rgram_${name} --may-refuse)
      set_tests_properties(rgram_long_${name} PROPERTIES
          LABELS rgram-long TIMEOUT 120 SKIP_RETURN_CODE 77)
    endforeach()
  endforeach()
endif()
