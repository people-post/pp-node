# A minimal project outside pp that adds pp-node the documented way (docs/BUILD.md § Adding pp-node to another project),
# after its own googletest and zlib (pp-specs cpp-source-layout CS019). CI's consumer job configures it; it fails here
# when pp-node adds what only its own build needs (binaries, tests, the lab) or a second googletest, zlib or sqlite.
#
#   cmake -S cmake/consumers/library -B build-consumer -G Ninja [-DPP_NODE_DIR=<checkout>]

cmake_minimum_required(VERSION 3.24)
project(pp_node_consumer LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# The consumer's own googletest and zlib, there before pp-node: they are kept, and no second one comes in.
include(FetchContent)
set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
FetchContent_Declare(googletest GIT_REPOSITORY https://github.com/google/googletest.git GIT_TAG v1.14.0)
set(ZLIB_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
FetchContent_Declare(zlib GIT_REPOSITORY https://github.com/madler/zlib.git GIT_TAG v1.3.1)
FetchContent_MakeAvailable(googletest zlib)
get_target_property(_consumer_gtest_dir gtest SOURCE_DIR)
get_target_property(_consumer_zlib_dir zlibstatic SOURCE_DIR)

get_filename_component(_default_dir "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
set(PP_NODE_DIR "${_default_dir}" CACHE PATH "The pp-node checkout to add")
add_subdirectory("${PP_NODE_DIR}" pp-node)

# Only what was asked for: no binaries, tests or labs, pp-node's or its dependencies' (any pp executable or test).
function(consumer_executables dir out)
  get_property(_targets DIRECTORY "${dir}" PROPERTY BUILDSYSTEM_TARGETS)
  set(_found "")
  foreach(_target IN LISTS _targets)
    get_target_property(_type ${_target} TYPE)
    if(_type STREQUAL "EXECUTABLE" AND (_target MATCHES "^pp[-_]" OR _target MATCHES "_test$"))
      list(APPEND _found ${_target})
    endif()
  endforeach()
  get_property(_subdirs DIRECTORY "${dir}" PROPERTY SUBDIRECTORIES)
  foreach(_subdir IN LISTS _subdirs)
    consumer_executables("${_subdir}" _below)
    list(APPEND _found ${_below})
  endforeach()
  set(${out} "${_found}" PARENT_SCOPE)
endfunction()
consumer_executables("${PP_NODE_DIR}" _executables)
if(_executables)
  message(FATAL_ERROR "pp-node added executables inside another project's build: ${_executables}")
endif()
get_target_property(_gtest_dir gtest SOURCE_DIR)
if(NOT _gtest_dir STREQUAL _consumer_gtest_dir)
  message(FATAL_ERROR "pp-node replaced the consumer's googletest")
endif()
if(TARGET zlib AND NOT TARGET zlibstatic)
  message(FATAL_ERROR "pp-node added a second zlib")
endif()
get_target_property(_zlib_dir zlibstatic SOURCE_DIR)
if(NOT _zlib_dir STREQUAL _consumer_zlib_dir)
  message(FATAL_ERROR "pp-node replaced the consumer's zlib")
endif()
foreach(_target pp::node_relay pp::node_mailbox pp::node_store pp::node_hosting SQLite::SQLite3)
  if(NOT TARGET ${_target})
    message(FATAL_ERROR "pp-node did not define ${_target}")
  endif()
endforeach()

add_executable(pp_node_consumer main.cpp)
target_link_libraries(pp_node_consumer PRIVATE pp::node_relay pp::node_mailbox)
