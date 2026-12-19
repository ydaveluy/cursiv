cmake_minimum_required(VERSION 3.30)

function(report generator)
  set(dir "${CMAKE_CURRENT_BINARY_DIR}/grammar_diagnostics/${generator}")
  file(MAKE_DIRECTORY "${dir}")
  execute_process(COMMAND "${${generator}}" "${dir}" COMMAND_ERROR_IS_FATAL ANY
      OUTPUT_VARIABLE stdout ERROR_VARIABLE stderr)
  set(conflicts "${stdout}" PARENT_SCOPE)
  set(warnings "${stderr}" PARENT_SCOPE)
endfunction()

set(ENV{CURSIV_CONFLICTS} 1)
report(GUARDED)
if(NOT conflicts MATCHES "state [0-9]+ on [^\n]+ --\n      after   [^\n]+\n      reduce  "
    OR conflicts MATCHES "shift   -> state 0\n")
  message(FATAL_ERROR "Incorrect conflict path: ${conflicts}")
endif()
report(FACTORING)
foreach(part IN ITEMS "local LR conflict" "after   'grouped:' 'x'"
    "Factoring::A alternative 1" "Factoring::A alternative 2"
    "a=A (b=B | c=C)" "a=A b=B | {S} a=A c=C")
  string(FIND "${conflicts}" "${part}" at)
  if(at EQUAL -1)
    message(FATAL_ERROR "Missing '${part}' in conflict report")
  endif()
endforeach()

report(CONDITIONS)
if(NOT conflicts MATCHES "local LR conflict[^\n]*\n      condition [0-9]+[^\n]*\n      reduce  ")
  message(FATAL_ERROR "Missing condition entry in conflict report: ${conflicts}")
endif()

unset(ENV{CURSIV_CONFLICTS})
report(FLAGS)
if(NOT warnings MATCHES "option\\(flag<&Decl::isConst>\\(e\\)\\)"
    OR NOT warnings MATCHES "Counted::Root sets Decl::isStatic"
    OR NOT warnings MATCHES "Init::Root sets Decl::isStatic"
    OR warnings MATCHES "Turned::Root sets Decl::(raw|isStatic)")
  message(FATAL_ERROR "Incorrect nullable flag warnings: ${warnings}")
endif()
report(INDENT)
if(warnings MATCHES "flag operand")
  message(FATAL_ERROR "Virtual tokens must consume a parser token: ${warnings}")
endif()

set(dir "${CMAKE_CURRENT_BINARY_DIR}/grammar_diagnostics/GUARDED")
file(SHA256 "${dir}/Table.hpp" before)
set(editor "${CMAKE_CURRENT_BINARY_DIR}/grammar_diagnostics/keywords.json")
file(WRITE "${editor}" [[{"repository":{"keywords":{"match":"old"}}}]])
execute_process(COMMAND "${FACTORING}" "--textmate=${editor}"
    "${CMAKE_CURRENT_BINARY_DIR}/grammar_diagnostics/FACTORING" COMMAND_ERROR_IS_FATAL ANY)
file(READ "${editor}" current)
foreach(name IN ITEMS invalid.json Module.cpp Module.hpp)
  if(name STREQUAL "Module.cpp")
    set(original [[{"repository":{"keywords":{"match":"old"}}}]])
    set(reason "two outputs resolve to")
  elseif(name STREQUAL "Module.hpp")
    set(original "${current}")
    set(reason "two outputs resolve to")
  else()
    set(original "{}")
    set(reason "repository.keywords.match")
  endif()
  file(WRITE "${dir}/${name}" "${original}")
  execute_process(COMMAND "${FACTORING}" "--textmate=${dir}/${name}" "${dir}"
      RESULT_VARIABLE result OUTPUT_QUIET ERROR_VARIABLE message)
  file(SHA256 "${dir}/Table.hpp" after)
  file(READ "${dir}/${name}" retained)
  if(result EQUAL 0 OR NOT message MATCHES "${reason}" OR NOT before STREQUAL after
      OR NOT retained STREQUAL original)
    message(FATAL_ERROR "A refused generation must preserve its inputs and outputs: ${message}")
  endif()
endforeach()

set(alias "${CMAKE_CURRENT_BINARY_DIR}/grammar_diagnostics/alias")
file(MAKE_DIRECTORY "${alias}")
file(COPY_FILE "${CMAKE_CURRENT_BINARY_DIR}/grammar_diagnostics/FACTORING/Module.cpp" "${alias}/Module.cpp")
file(CREATE_LINK "${alias}/Module.cpp" "${alias}/Parser.cpp" SYMBOLIC RESULT link)
if(link STREQUAL "0")
  file(SHA256 "${alias}/Module.cpp" original)
  file(WRITE "${alias}/Table.hpp" "before")
  execute_process(COMMAND "${FACTORING}" "${alias}" RESULT_VARIABLE result OUTPUT_QUIET ERROR_VARIABLE message)
  file(SHA256 "${alias}/Module.cpp" retained)
  file(READ "${alias}/Table.hpp" table)
  if(result EQUAL 0 OR NOT message MATCHES "two outputs resolve to" OR NOT retained STREQUAL original
      OR NOT table STREQUAL "before")
    message(FATAL_ERROR "Two generated files shared a destination: ${message}")
  endif()
endif()

# A writer clears what a killed generator left staged, even with nothing to
# write. Where flock(1) exists, the writer starts once flock holds the
# directory, and must wait for it.
set(dir "${CMAKE_CURRENT_BINARY_DIR}/grammar_diagnostics/FACTORING")
file(MAKE_DIRECTORY "${dir}/.cursiv-gen")
file(WRITE "${dir}/.cursiv-gen/0" "killed")
set(run COMMAND "${FACTORING}" "${dir}")
find_program(FLOCK flock)
if(FLOCK)
  set(run COMMAND "${FLOCK}" "${dir}" sh -c "echo && sleep 1"
      COMMAND sh -c "read line && exec \"$0\" \"$1\"" "${FACTORING}" "${dir}")
endif()
execute_process(${run} RESULTS_VARIABLE results OUTPUT_QUIET ERROR_VARIABLE message)
if(NOT results MATCHES "^(0;)?0$" OR EXISTS "${dir}/.cursiv-gen")
  message(FATAL_ERROR "A writer must wait for the directory and clear its stage: ${results} ${message}")
endif()
