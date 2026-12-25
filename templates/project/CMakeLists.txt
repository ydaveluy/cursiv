cmake_minimum_required(VERSION 3.30)
project(@CURSIV_NEW_ID@ LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
# An optimized build, unless the configure names another type.
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

include(FetchContent)
# An installed Cursiv is used when CMake finds one; otherwise Cursiv is
# downloaded at the tag below. To build against a local copy of Cursiv
# instead, configure with `-DFETCHCONTENT_SOURCE_DIR_CURSIV=<path>`.
FetchContent_Declare(cursiv
    GIT_REPOSITORY https://github.com/ydaveluy/cursiv.git
    GIT_TAG        @CURSIV_NEW_TAG@
    FIND_PACKAGE_ARGS CONFIG)
FetchContent_MakeAvailable(cursiv)

enable_testing()
add_subdirectory(src)
add_subdirectory(tests)
