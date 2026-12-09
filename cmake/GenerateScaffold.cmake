# Run: cmake -DOUT=<path> [-DCURSIV_TAG=<tag>] -P cmake/GenerateScaffold.cmake
# Packs the project templates and shared configuration into the scaffolder
# that the documentation site publishes.
cmake_minimum_required(VERSION 3.14)

if(NOT DEFINED CURSIV_TAG)
  set(CURSIV_TAG "main")
endif()

if(NOT DEFINED OUT)
  message(FATAL_ERROR "OUT is required: cmake -DOUT=<path> -P cmake/GenerateScaffold.cmake")
endif()

set(_root "${CMAKE_CURRENT_LIST_DIR}/..")
set(_tpl_dir "${_root}/templates/project")

file(GLOB_RECURSE _files RELATIVE "${_tpl_dir}" "${_tpl_dir}/*")

set(_body "")
foreach(_rel IN LISTS _files)
  file(READ "${_tpl_dir}/${_rel}" _content)
  string(APPEND _body
    "_cursiv_new_emit([==[${_rel}]==] [==[${_content}]==])\n")
endforeach()
# Files the project shares with this repository. Its .clang-format is not one
# of them: templates/project/ carries its own.
foreach(_rel IN ITEMS CMakePresets.json cmake/wasi.cmake cmake/wasi-platform.cmake
                      tools/fetch-wasi-sdk.cmake)
  file(READ "${_root}/${_rel}" _content)
  string(APPEND _body
      "_cursiv_new_emit([==[${_rel}]==] [==[${_content}]==])\n")
endforeach()

# Every word the project's C++ spells outside comments and literals, which one
# pass strips left to right: NAME, the grammar class, must be none of them.
set(_words "")
foreach(_rel IN LISTS _files)
  if(_rel MATCHES "\\.(hpp|cpp)$")
    file(READ "${_tpl_dir}/${_rel}" _content)
    string(REGEX REPLACE
        "R\"\\(([^)]|\\)+[^)\"])*\\)+\"|\"([^\"\\\\\n]|\\\\.)*\"|'([^'\\\\\n]|\\\\.)*'|//[^\n]*|/\\*([^*]|\\*+[^*/])*\\*+/"
        " " _content "${_content}")
    string(REGEX MATCHALL "[A-Za-z_][A-Za-z0-9_]*" _found "${_content}")
    list(APPEND _words ${_found})
  endif()
endforeach()
list(REMOVE_DUPLICATES _words)
list(SORT _words)
string(JOIN " " CURSIV_USED_WORDS ${_words})

file(READ "${CMAKE_CURRENT_LIST_DIR}/cursiv-new.cmake.in" _head)
string(CONFIGURE "${_head}" _head @ONLY)
set(_banner
"# =============================================================================
# GENERATED FILE -- DO NOT EDIT.
# Produced by cmake/GenerateScaffold.cmake from cmake/cursiv-new.cmake.in and
# templates/project/, CMakePresets.json, cmake/wasi.cmake,
# cmake/wasi-platform.cmake and tools/fetch-wasi-sdk.cmake.
# =============================================================================
")
file(WRITE "${OUT}" "${_banner}${_head}\n${_body}\n_cursiv_new_finish()\n")
message(STATUS "Wrote ${OUT} (${CURSIV_TAG})")
