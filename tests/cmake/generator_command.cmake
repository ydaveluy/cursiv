cmake_minimum_required(VERSION 3.30)

set(work "${CMAKE_CURRENT_BINARY_DIR}/generator_command")
file(REMOVE_RECURSE "${work}")

function(report generator)
  set(dir "${work}/${generator}")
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
  message(FATAL_ERROR "conflict report: wrong path to a cell: ${conflicts}")
endif()
report(FACTORING)
foreach(part IN ITEMS "local LR conflict" "after   'grouped:' 'x'"
    "Factoring::A alternative 1" "Factoring::A alternative 2"
    "a=A (b=B | c=C)" "a=A b=B | {S} a=A c=C")
  string(FIND "${conflicts}" "${part}" at)
  if(at EQUAL -1)
    message(FATAL_ERROR "conflict report: '${part}' is missing: ${conflicts}")
  endif()
endforeach()

report(CONDITIONS)
if(NOT conflicts MATCHES "local LR conflict[^\n]*\n      condition [0-9]+[^\n]*\n      reduce  ")
  message(FATAL_ERROR "conflict report: the condition is missing: ${conflicts}")
endif()

unset(ENV{CURSIV_CONFLICTS})
report(FLAGS)
if(NOT warnings MATCHES "option\\(flag<&Decl::isConst>\\(e\\)\\)"
    OR NOT warnings MATCHES "Counted::Root sets Decl::isStatic"
    OR NOT warnings MATCHES "Init::Root sets Decl::isStatic"
    OR warnings MATCHES "Turned::Root sets Decl::(raw|isStatic)")
  message(FATAL_ERROR "nullable flags: wrong warnings: ${warnings}")
endif()
report(INDENT)
if(warnings MATCHES "flag operand")
  message(FATAL_ERROR "nullable flags: a virtual token is taken for nothing read: ${warnings}")
endif()

# A refused generation leaves its editor file and its directory as they were:
# an editor file with no keywords to replace, one that is also an output even
# when it is up to date, and two outputs that are one file.
set(editor "${work}/keywords.json")
set(keywords [[{"repository":{"keywords":{"match":"old"}}}]])
file(WRITE "${editor}" "${keywords}")
execute_process(COMMAND "${GUARDED}" "--textmate=${editor}" "${work}/GUARDED"
    COMMAND_ERROR_IS_FATAL ANY)
file(READ "${editor}" current)
set(dir "${work}/refused")
function(refused name content reason)
  file(WRITE "${dir}/Table.hpp" "before")
  file(WRITE "${dir}/${name}" "${content}")
  execute_process(COMMAND "${GUARDED}" ${ARGN} "${dir}"
      RESULT_VARIABLE result OUTPUT_QUIET ERROR_VARIABLE message)
  file(READ "${dir}/Table.hpp" table)
  file(READ "${dir}/${name}" retained)
  if(result EQUAL 0 OR NOT message MATCHES "${reason}" OR NOT table STREQUAL "before"
      OR NOT retained STREQUAL content)
    message(FATAL_ERROR "outputs: a refusal over ${name} is missing or wrote a file: ${message}")
  endif()
endfunction()
refused(invalid.json "{}" "repository.keywords.match" "--textmate=${dir}/invalid.json")
refused(Module.cpp "${keywords}" "two outputs resolve to" "--textmate=${dir}/Module.cpp")
refused(Module.hpp "${current}" "two outputs resolve to" "--textmate=${dir}/Module.hpp")
file(CREATE_LINK "${dir}/Module.cpp" "${dir}/Parser.cpp" SYMBOLIC RESULT link)
if(link STREQUAL "0")
  refused(Module.cpp "before" "two outputs resolve to")
endif()

# A writer clears what a killed generator left staged, even with nothing to
# write. Where the generator locks with flock, the writer starts once flock(1)
# holds the directory, and must wait: the holder stages a file before it leaves.
set(dir "${work}/INDENT")
file(MAKE_DIRECTORY "${dir}/.cursiv-gen")
file(WRITE "${dir}/.cursiv-gen/0" "killed")
set(run COMMAND "${INDENT}" "${dir}")
find_program(FLOCK flock)
if(UNIX AND FLOCK)
  set(run COMMAND "${FLOCK}" "${dir}" sh -c "echo && sleep 1 && mkdir -p \"$0/.cursiv-gen\" && echo late > \"$0/.cursiv-gen/1\"" "${dir}"
      COMMAND sh -c "read line && exec \"$0\" \"$1\"" "${INDENT}" "${dir}")
endif()
execute_process(${run} RESULTS_VARIABLE results OUTPUT_QUIET ERROR_VARIABLE message)
if(NOT results MATCHES "^(0;)?0$" OR EXISTS "${dir}/.cursiv-gen")
  message(FATAL_ERROR "shared directory: a writer did not wait for it or clear its stage: ${results} ${message}")
endif()
