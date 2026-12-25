# Fetches and verifies the pinned wasi-sdk, one checksum per host, where the
# WASI presets find it. The documentation site publishes this script.
#   cmake -P fetch-wasi-sdk.cmake                 # to ~/wasi-sdk
#   cmake -DDEST=<dir> -P fetch-wasi-sdk.cmake
cmake_minimum_required(VERSION 3.30)

set(_version 35.0)
set(_release https://github.com/WebAssembly/wasi-sdk/releases/download/wasi-sdk-35)
set(_sha256_x86_64_linux 92848e3c1e3ba924d88489232ab916af7e7ff143ae9dd5f0e437ee0ba4e88d72)
set(_sha256_arm64_linux 9f80f1cf1a9fcbcd205a9ac1f0a73b3e979b1f21a91838969429a4fd6401c76d)
set(_sha256_x86_64_macos 6499bc021cfe4d9130505ea54e3fa2334c994db8839051fb400eefbbe55f3b52)
set(_sha256_arm64_macos 257b6c4cf1fa06006418c59e7c53a5ccf7d7020a8f18698ddef5550c17db3109)
set(_sha256_x86_64_windows 1b7b1a913800d15a033e70ec0d2ea5809023e683e08d0d57fd88c752545935ab)
set(_sha256_arm64_windows 954213d3a1dd008ae82d0b028a1721f51dc1dd4c41b1ec12595b8c7ebff4e7c5)

if(NOT DEFINED DEST)
  if(CMAKE_HOST_WIN32)
    file(TO_CMAKE_PATH "$ENV{USERPROFILE}" _home)
  else()
    set(_home "$ENV{HOME}")
  endif()
  set(DEST "${_home}/wasi-sdk")
endif()

# Nothing here overwrites what it did not write.
if(EXISTS "${DEST}")
  set(_installed "")
  if(EXISTS "${DEST}/VERSION")
    file(STRINGS "${DEST}/VERSION" _installed LIMIT_COUNT 1)
  endif()
  # Build metadata may follow the version after a `+`.
  if(_installed MATCHES "^${_version}([+]|$)")
    message(STATUS "already installed: ${DEST} (${_version})")
    return()
  endif()
  message(FATAL_ERROR "${DEST} exists and is not wasi-sdk ${_version}: "
                      "remove it, or choose another with -DDEST=<dir>")
endif()

string(TOLOWER "${CMAKE_HOST_SYSTEM_NAME}" _os)
if(_os STREQUAL "darwin")
  set(_os macos)
endif()
cmake_host_system_information(RESULT _arch QUERY OS_PLATFORM)
string(TOLOWER "${_arch}" _arch)
if(_arch STREQUAL "amd64")
  set(_arch x86_64)
elseif(_arch STREQUAL "aarch64")
  set(_arch arm64)
endif()
set(_sha256 "${_sha256_${_arch}_${_os}}")
if(NOT _sha256)
  message(FATAL_ERROR "wasi-sdk ${_version} has no release for ${_arch} ${_os}")
endif()

# Unpacked beside DEST, then moved in one step: an interrupted run leaves no
# half SDK there.
set(FETCHCONTENT_BASE_DIR "${DEST}.fetching")
message(STATUS "fetching wasi-sdk ${_version} to ${DEST}")
include(FetchContent)
FetchContent_Populate(wasi_sdk
    URL        ${_release}/wasi-sdk-${_version}-${_arch}-${_os}.tar.gz
    URL_HASH   SHA256=${_sha256}
    SOURCE_DIR "${FETCHCONTENT_BASE_DIR}/sdk"
    BINARY_DIR "${FETCHCONTENT_BASE_DIR}/build")
file(RENAME "${FETCHCONTENT_BASE_DIR}/sdk" "${DEST}")
file(REMOVE_RECURSE "${FETCHCONTENT_BASE_DIR}")
message(STATUS "installed: ${DEST} (${_version})")
