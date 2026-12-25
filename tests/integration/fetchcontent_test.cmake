# A consumer's project: no generated source in its tree, no engine header
# named, and touching its own unit rebuilds that unit and the link. Configured
# alone, then built in the scaffolded project's tree, where Cursiv is compiled.
cmake_minimum_required(VERSION 3.30)

file(READ ${SOURCE}/main.cpp _app)
if(_app MATCHES "#include \"cursiv/")
  message(FATAL_ERROR "the consumer names an engine header: the module exists "
                      "so the application does not have to")
endif()

file(REMOVE_RECURSE ${WORK})
execute_process(
    COMMAND ${CMAKE_COMMAND} -S ${SOURCE} -B ${WORK} -G Ninja
            -DCMAKE_CXX_COMPILER=${CXX}
            "-DCMAKE_CXX_FLAGS=${FLAGS}"
            -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
            -DCURSIV_SOURCE_DIR=${CURSIV}
            -DCURSIV_BUILD_TESTS=OFF
            -DCURSIV_WARNINGS_AS_ERRORS=ON
            ${OPTIONS}
    RESULT_VARIABLE _rc)
if(NOT _rc EQUAL 0)
  message(FATAL_ERROR "consumer configure failed (${_rc})")
endif()
file(STRINGS ${WORK}/CMakeCache.txt _type REGEX "^CMAKE_BUILD_TYPE:[A-Z]+=.")
if(_type)
  message(FATAL_ERROR "Cursiv chose its consumer's build type: ${_type}")
endif()

# Strict Cursiv builds must leave the consumer, generator and generated code
# in control of their own warnings, including flags inherited through linking.
file(READ "${WORK}/compile_commands.json" _commands)
string(JSON _count LENGTH "${_commands}")
math(EXPR _last "${_count} - 1")
set(_checked "")
foreach(_i RANGE ${_last})
  string(JSON _command GET "${_commands}" ${_i} command)
  if(_command MATCHES "-fno-stack-protector")
    message(FATAL_ERROR "Cursiv disabled the consumer's stack protection: ${_command}")
  endif()
  if(_command MATCHES "CMakeFiles[/\\](consumer|tiny_gen|tinyGenerated)[.]dir[/\\]")
    list(APPEND _checked "${CMAKE_MATCH_1}")
    if(_command MATCHES "(^|[ \t])(-Wall|-Wextra|-Werror)([ \t]|$)")
      message(FATAL_ERROR "Cursiv imposed warning flags on its consumer: ${_command}")
    endif()
  endif()
endforeach()
list(REMOVE_DUPLICATES _checked)
list(LENGTH _checked _count)
if(NOT _count EQUAL 3)
  message(FATAL_ERROR "Consumer warning policy checked ${_count} targets instead "
                      "of 3. The last command:\n${_command}")
endif()

# Every command of the default target, from a tree where nothing is built.
execute_process(COMMAND ${CMAKE_COMMAND} --build ${WORK} -- -t commands all
    OUTPUT_VARIABLE _plan COMMAND_ERROR_IS_FATAL ANY)
if(_plan MATCHES "CMakeFiles[/\\](cursivCli|cursivLsp|cursivMcp|cursivTest)[.]dir[/\\]")
  message(FATAL_ERROR "A core-only consumer builds unused services: ${CMAKE_MATCH_1}")
endif()

# The consumer becomes a directory of the scaffolded project: the build that
# follows compiles its own sources and nothing of Cursiv.
set(_build ${PROJECT}/build)
file(APPEND ${PROJECT}/CMakeLists.txt "add_subdirectory(\"${SOURCE}\" consumer)\n")
execute_process(COMMAND ${CMAKE_COMMAND} -S ${PROJECT} -B ${_build}
    RESULT_VARIABLE _rc OUTPUT_VARIABLE _log ERROR_VARIABLE _log)
if(NOT _rc EQUAL 0)
  message(FATAL_ERROR "the scaffolded project did not take the consumer (${_rc})\n${_log}")
endif()
execute_process(COMMAND ${CMAKE_COMMAND} --build ${_build}
                        --target consumer tiny_bench tiny_generated_bench tiny_services_bench
                RESULT_VARIABLE _rc)
if(NOT _rc EQUAL 0)
  message(FATAL_ERROR "consumer build failed (${_rc})")
endif()

execute_process(COMMAND ${CMAKE_CTEST_COMMAND} --test-dir ${_build}
                        --output-on-failure -R consumer_benchmark
                RESULT_VARIABLE _rc)
if(NOT _rc EQUAL 0)
  message(FATAL_ERROR "consumer benchmark failed (${_rc})")
endif()

set(_consumer ${_build}/consumer/consumer)
if(EXISTS ${_consumer}.exe)
  string(APPEND _consumer .exe)
endif()
execute_process(COMMAND ${_consumer} RESULT_VARIABLE _rc)
if(NOT _rc EQUAL 0)
  message(FATAL_ERROR "the consumer did not read its own language (${_rc})")
endif()

# A transitive grammar include must rebuild the generator and rerun generation.
file(TOUCH ${SOURCE}/core/tiny/ast.hpp)
execute_process(COMMAND ${CMAKE_COMMAND} --build ${_build} --target consumer
    RESULT_VARIABLE _rc OUTPUT_VARIABLE _log ERROR_VARIABLE _log)
if(NOT _rc EQUAL 0 OR NOT _log MATCHES "tiny: writing")
  message(FATAL_ERROR "a grammar include did not trigger generation\n${_log}")
endif()

# Touching the application's own unit compiles that unit and links it, nothing
# of the module.
file(TOUCH ${SOURCE}/main.cpp)
execute_process(COMMAND ${CMAKE_COMMAND} --build ${_build} --target consumer
    RESULT_VARIABLE _rc OUTPUT_VARIABLE _log ERROR_VARIABLE _log)
if(NOT _rc EQUAL 0)
  message(FATAL_ERROR "consumer rebuild failed (${_rc})\n${_log}")
endif()
string(REGEX MATCHALL "\\[[0-9]+/[0-9]+\\] (Building|Linking) [^\n]*" _steps "${_log}")
list(LENGTH _steps _count)
if(NOT _count EQUAL 2)
  message(FATAL_ERROR "touching the application's unit compiles and links "
                      "${_count} times, not once each: the module is not holding "
                      "the metaprogram\n${_log}")
endif()

# That unit reads the module's header, and through it neither the grammar nor
# what reads one.
set(_unit consumer/CMakeFiles/consumer.dir/main.cpp.o)
if(NOT EXISTS ${_build}/${_unit})
  string(APPEND _unit bj)
endif()
execute_process(COMMAND ${CMAKE_COMMAND} --build ${_build} -- -t deps ${_unit}
    OUTPUT_VARIABLE _reads COMMAND_ERROR_IS_FATAL ANY)
if(NOT _reads MATCHES "generated[/\\]Tiny[/\\]Module[.]hpp"
   OR _reads MATCHES "[^\n]*([/\\]cursiv[/\\]engine[/\\]|GrammarSpec[.]hpp|core[/\\]tiny[/\\])[^\n]*")
  message(FATAL_ERROR "the application's unit reads the grammar: ${CMAKE_MATCH_0}")
endif()

# Cross compiled, the host's generator still reads the grammar with its
# directory's definitions. Configured only, as on a Windows host, whose
# executables have a suffix, with the target's toolchain and compiler named by
# the environment: the host tree takes neither.
set(_cross ${WORK}-cross)
file(REMOVE_RECURSE ${_cross})
file(WRITE ${_cross}/windows-host.cmake "set(CMAKE_HOST_WIN32 1)\n")
set(_cxx ${CXX})
if(NOT CMAKE_HOST_WIN32)
  set(_cxx ${_cross}/target-c++)
  file(WRITE ${_cxx} "#!/bin/sh\nexec '${CXX}' \"$@\"\n")
  file(CHMOD ${_cxx} PERMISSIONS OWNER_READ OWNER_WRITE OWNER_EXECUTE)
endif()
file(WRITE ${_cross}/toolchain.cmake "
if(CURSIV_HOST_MANIFEST)
  message(FATAL_ERROR \"the host tree reads the target's toolchain\")
endif()
set(CMAKE_SYSTEM_NAME ${CMAKE_HOST_SYSTEM_NAME})
set(CMAKE_CXX_COMPILER \"${_cxx}\")
")
execute_process(
    COMMAND ${CMAKE_COMMAND} -E env CXX=${_cxx}
            CMAKE_TOOLCHAIN_FILE=${_cross}/toolchain.cmake
            ${CMAKE_COMMAND} -S ${SOURCE} -B ${_cross} -G Ninja
            -DCMAKE_BUILD_TYPE=Release
            -DCURSIV_SOURCE_DIR=${CURSIV}
            -DCURSIV_BUILD_TESTS=OFF
            -DCMAKE_PROJECT_cursiv_INCLUDE=${_cross}/windows-host.cmake
            ${OPTIONS}
    RESULT_VARIABLE _rc OUTPUT_VARIABLE _log ERROR_VARIABLE _log)
if(NOT _rc EQUAL 0)
  message(FATAL_ERROR "cross consumer configure failed (${_rc})\n${_log}")
endif()
file(READ ${_cross}/host-tools/build.ninja _host)
string(REGEX MATCHALL "[^\n]*CURSIV_GEN_ID=[^\n]*" _generators "${_host}")
if(NOT _generators MATCHES "-DTINY_CONSUMER=1")
  message(FATAL_ERROR "the cross build's generator misses its directory's definitions")
endif()
file(READ ${_cross}/build.ninja _target)
string(REGEX MATCHALL "host-tools/gen/[a-z_]+([.]exe)?" _generators "${_target}")
list(FILTER _generators EXCLUDE REGEX "[.]exe$")
if(NOT _target MATCHES "host-tools/gen/tiny_gen" OR _generators)
  message(FATAL_ERROR "the cross build misnames its generators: ${_generators}")
endif()
file(READ ${_cross}/host-tools/CMakeCache.txt _host)
if(_host MATCHES "target-c[+][+]")
  message(FATAL_ERROR "the host tree uses the target's compiler")
endif()
if(EXISTS ${_cross}/host-tools/_deps)
  message(FATAL_ERROR "the generators need a download")
endif()

message(STATUS "consumer: builds, reads, and rebuilds its own unit alone")
