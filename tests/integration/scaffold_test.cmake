# Runs `docs/cursiv-new.cmake`, then configures, builds and tests the project
# as its README says, from a tree with nothing generated in it, then against
# the installed package.
cmake_minimum_required(VERSION 3.30)

file(REMOVE_RECURSE ${WORK})
file(MAKE_DIRECTORY ${WORK})

function(_step what)
  execute_process(COMMAND ${ARGN} WORKING_DIRECTORY ${WORK}
                  RESULT_VARIABLE _rc OUTPUT_VARIABLE _log ERROR_VARIABLE _log)
  if(NOT _rc EQUAL 0)
    message(FATAL_ERROR "${what} failed (${_rc})\n${_log}")
  endif()
endfunction()

# The published scaffolder is packed from the templates: this catches a
# template edited without repacking.
_step("repacking the scaffolder" ${CMAKE_COMMAND} -DOUT=${WORK}/packed.cmake
      -P ${GENERATE})
execute_process(COMMAND ${CMAKE_COMMAND} -E compare_files --ignore-eol
                        ${WORK}/packed.cmake ${SCAFFOLD} RESULT_VARIABLE _rc)
if(NOT _rc EQUAL 0)
  execute_process(COMMAND git diff --no-index -U0 -- ${SCAFFOLD} ${WORK}/packed.cmake
                  OUTPUT_VARIABLE _diff ERROR_QUIET)
  string(SUBSTRING "${_diff}" 0 2000 _diff)
  message(FATAL_ERROR "${SCAFFOLD} is behind templates/project: repack it with "
                      "cmake -P cmake/GenerateScaffold.cmake\n${_diff}")
endif()

# A name can be lexically valid yet reserve the generated namespace in C++.
foreach(_name IN ITEMS Class Foo__Bar _Hidden)
  execute_process(COMMAND ${CMAKE_COMMAND} -DNAME=${_name}
      -DDIR=${WORK}/reserved-${_name} -P ${SCAFFOLD}
      RESULT_VARIABLE _rc OUTPUT_VARIABLE _log ERROR_VARIABLE _log)
  if(_rc EQUAL 0 OR NOT _log MATCHES "reserved C[+][+] identifiers")
    message(FATAL_ERROR "the scaffold accepted reserved name ${_name}: ${_log}")
  endif()
endforeach()

# A name whose namespace or targets the project already has beside it.
foreach(_name IN ITEMS Main MAIN Std Std17 Posix Cursiv)
  execute_process(COMMAND ${CMAKE_COMMAND} -DNAME=${_name}
      -DDIR=${WORK}/taken-${_name} -P ${SCAFFOLD}
      RESULT_VARIABLE _rc OUTPUT_VARIABLE _log ERROR_VARIABLE _log)
  if(_rc EQUAL 0 OR NOT _log MATCHES "nor[ \n]+main,[ \n]+std,[ \n]+posix[ \n]+or[ \n]+cursiv"
     OR EXISTS ${WORK}/taken-${_name})
    message(FATAL_ERROR "the scaffold accepted name ${_name}: ${_log}")
  endif()
endforeach()

# A name the project's C++ already uses, which as the grammar class would hide
# it: a rule of the starter grammar, or a word of the grammar language.
foreach(_name IN ITEMS Model Person terminal ID kw)
  execute_process(COMMAND ${CMAKE_COMMAND} -DNAME=${_name}
      -DDIR=${WORK}/used-${_name} -P ${SCAFFOLD}
      RESULT_VARIABLE _rc OUTPUT_VARIABLE _log ERROR_VARIABLE _log)
  if(_rc EQUAL 0 OR NOT _log MATCHES "already uses" OR EXISTS ${WORK}/used-${_name})
    message(FATAL_ERROR "the scaffold accepted name ${_name}: ${_log}")
  endif()
endforeach()

# An extension ends file names and is written into CMake and JSON as is.
foreach(_ext IN ITEMS "." ".bad\"" ".x/../../outside" ".a;b" "rcp")
  execute_process(COMMAND ${CMAKE_COMMAND} -DNAME=Ext "-DEXT=${_ext}"
      -DDIR=${WORK}/ext -P ${SCAFFOLD}
      RESULT_VARIABLE _rc OUTPUT_VARIABLE _log ERROR_VARIABLE _log)
  if(_rc EQUAL 0 OR NOT _log MATCHES "EXT must be")
    message(FATAL_ERROR "the scaffold accepted extension '${_ext}': ${_log}")
  endif()
endforeach()
if(EXISTS ${WORK}/ext OR EXISTS ${WORK}/outside)
  message(FATAL_ERROR "a refused extension still wrote files")
endif()

# No is a valid identifier even though CMake evaluates it as false.
_step("the scaffolder" ${CMAKE_COMMAND} -DNAME=No -P ${SCAFFOLD})
set(_project ${WORK}/no)

# The build writes the grammar's keywords into the editor's TextMate file, so a
# stale list there comes back as the grammar spells it.
set(_syntax ${_project}/vscode/syntaxes/no.tmLanguage.json)
file(READ ${_syntax} _json)
string(JSON _json SET "${_json}" repository keywords match [["stale"]])
file(WRITE ${_syntax} "${_json}")

# One configure and one build over a tree without generated sources, as the
# scaffolded README prints them. `fetchcontent_test` builds its consumer in
# this tree: Cursiv is compiled here under the consumer's flags.
_step("the configure" ${CMAKE_COMMAND} -S ${_project} -B ${_project}/build
      -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_COMPILER=${CXX}
      "-DCMAKE_CXX_FLAGS=${FLAGS}" -DCURSIV_WARNINGS_AS_ERRORS=${STRICT}
      -DCURSIV_SOURCE_DIR=${CURSIV})
string(TIMESTAMP _t0 "%s")
_step("the build" ${CMAKE_COMMAND} --build ${_project}/build)
string(TIMESTAMP _t1 "%s")
# The consumer's own unit is judged against the time of this build.
math(EXPR _built "${_t1} - ${_t0}")
file(WRITE ${_project}/build/seconds ${_built})
file(READ ${_syntax} _json)
string(JSON _match GET "${_json}" repository keywords match)
if(NOT _match STREQUAL [=[(?<![0-9A-Z_a-z])(person|Hello)(?![0-9A-Z_a-z])]=])
  message(FATAL_ERROR "the build did not write the keywords into ${_syntax}: ${_match}")
endif()
_step("the tests" ${CMAKE_CTEST_COMMAND} --test-dir ${_project}/build
      --output-on-failure)
set(_bench ${_project}/build/src/no_bench)
if(EXISTS ${_bench}.exe)
  string(APPEND _bench .exe)
endif()
_step("the benchmark" ${_bench}
      ${_project}/example/hello.no --iterations 1
      --json ${WORK}/benchmark.json)
file(READ ${WORK}/benchmark.json _bench)
string(JSON _completion TYPE "${_bench}" rows 0 lsp completion ms)
string(JSON _stages LENGTH "${_bench}" rows 0 stages)
if(NOT _completion STREQUAL "NUMBER" OR NOT _stages EQUAL 5)
  message(FATAL_ERROR "the scaffold's benchmark does not measure LSP completion")
endif()

# The same project against this build once installed. Disconnected, a package
# that is not found is an error, never a download.
_step("the install" ${CMAKE_COMMAND} --install ${BUILD} --prefix ${WORK}/prefix)
if(CXX_ID STREQUAL "MSVC" AND BUILD_TYPE STREQUAL "Debug")
  set(_packagePreset --preset msvc-debug)
endif()
_step("the configure against the package" ${CMAKE_COMMAND} ${_packagePreset} -S ${_project}
      -B ${_project}/build-package -G Ninja -DCMAKE_BUILD_TYPE=${BUILD_TYPE}
      -DCMAKE_CXX_COMPILER=${CXX} "-DCMAKE_CXX_FLAGS=${BUILD_FLAGS}"
      "-DCMAKE_EXE_LINKER_FLAGS=${BUILD_LINK_FLAGS}"
      -DCMAKE_PREFIX_PATH=${WORK}/prefix -DFETCHCONTENT_FULLY_DISCONNECTED=ON)
_step("the build against the package" ${CMAKE_COMMAND} --build ${_project}/build-package)
_step("the tests against the package" ${CMAKE_CTEST_COMMAND}
      --test-dir ${_project}/build-package --output-on-failure)

# Each package has its own include root: the language core cannot reach the
# server by either spelling, so a forbidden include is a compile error.
set(_probe ${_project}/src/core/no/Probe.cpp)
foreach(_header IN ITEMS no/LspModule.hpp lsp/no/LspModule.hpp)
  file(WRITE ${_probe} "#include \"${_header}\"\n")
  execute_process(COMMAND ${CMAKE_COMMAND} --build ${_project}/build --target noCore
                  RESULT_VARIABLE _rc OUTPUT_VARIABLE _log ERROR_VARIABLE _log)
  file(REMOVE ${_probe})
  if(_rc EQUAL 0 OR NOT _log MATCHES "LspModule[.]hpp")
    message(FATAL_ERROR "the language core reached ${_header}: ${_log}")
  endif()
endforeach()

# A source under cli/ builds into a library, and the command line still links.
file(WRITE ${_project}/src/cli/no/Extra.cpp
     "namespace no { int extra(); int extra() { return 1; } }\n")
_step("the configure with a command-line library" ${CMAKE_COMMAND}
      -S ${_project} -B ${_project}/build)
_step("the command-line library" ${CMAKE_COMMAND} --build ${_project}/build
      --target noCli no_cli)
file(REMOVE_RECURSE ${_project}/src/cli)

# Optional parts can be removed without editing the generated CMake files.
file(REMOVE ${_project}/src/bench.cpp)
_step("the configure without benchmark" ${CMAKE_COMMAND}
      -S ${_project} -B ${_project}/build)
file(REMOVE ${_project}/src/cli.cpp ${_project}/src/lsp.cpp)
file(REMOVE_RECURSE ${_project}/src/lsp)
_step("the core-only configure" ${CMAKE_COMMAND} -S ${_project} -B ${_project}/build)
_step("the core-only build" ${CMAKE_COMMAND} --build ${_project}/build)
_step("the core-only tests" ${CMAKE_CTEST_COMMAND} --test-dir ${_project}/build
      --output-on-failure)
execute_process(COMMAND ${CMAKE_CTEST_COMMAND} --test-dir ${_project}/build
    --show-only=json-v1 OUTPUT_VARIABLE _tests COMMAND_ERROR_IS_FATAL ANY)
string(JSON _count LENGTH "${_tests}" tests)
if(NOT _count EQUAL 1)
  message(FATAL_ERROR "the core-only scaffold registers ${_count} tests instead of one")
endif()

message(STATUS "scaffold: a new language configures, generates, builds and parses")
