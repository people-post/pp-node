# pp-node (people-post): the headless mesh node — its two builds
# (pp-node, pp-node-plus; projects/node-relay NR001), its add-on and ledger services (capabilities/relay,
# capabilities/mailbox, capabilities/ledger), what a node hosts for the mesh (node: src/hosting), its packaging, tests and
# lab tools. The capabilities it builds on (base, product, people, net) are pp-cpp-core's, at the pin
# (cmake/PpPins.cmake); the mesh and Amp are added here (cmake/PpCppMesh.cmake, cmake/PpCppAmp.cmake). Linux and macOS:
#
#   cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
#   cmake --build build --target pp-node pp-node-plus
#   ctest --test-dir build
#
# On Windows the capabilities and their tests only (-DPP_NODE_BUILD_APPS=OFF), as an app builds them there.
#
# The binaries are under build/src/app/node, where the build of an app that pins this repo puts them too (the scripts
# and labs find them there): such an app adds this repo's folders to its own configure.
cmake_minimum_required(VERSION 3.24)

get_filename_component(_pp_root "${CMAKE_CURRENT_SOURCE_DIR}" ABSOLUTE)
list(APPEND CMAKE_MODULE_PATH "${_pp_root}/cmake")
include(CompilerCache)
pp_configure_compiler_cache()

# A release passes both from its tag (release.yml); a development build is this line's.
set(PP_VERSION "10.2.0" CACHE STRING "Numeric pp-node version for CMake project()")
set(PP_RELEASE_VERSION "" CACHE STRING "Full release version (e.g. 10.1.0-rc.1); empty: PP_VERSION")

project(pp-node VERSION ${PP_VERSION} LANGUAGES CXX C)
# pp-node's own default build type (Release, on a single-config generator, when none is given), set here rather than
# relying on pp-cpp-core's root to force it (cpp-source-layout CS018). Only at the top level: a project that adds pp-node
# keeps its own.
if(PROJECT_IS_TOP_LEVEL AND NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()
option(PP_NODE_BUILD_APPS "The pp-node binaries; OFF: the capabilities and their tests only" ON)
# On in this repository's own build, off when another project adds pp-node (pp-specs CS014, proposed).
option(PP_NODE_BUILD_LAB "The node lab's client, pp-node-lab-client (tools/lab/README.md)" ${PROJECT_IS_TOP_LEVEL})
if(CMAKE_SYSTEM_NAME MATCHES "iOS|Android" OR (WIN32 AND PP_NODE_BUILD_APPS))
  message(FATAL_ERROR "pp-node builds on Linux and macOS (on Windows its capabilities only: -DPP_NODE_BUILD_APPS=OFF)")
endif()

set(PP_HEADLESS ON CACHE BOOL "Headless: pp-node draws nothing" FORCE)
set(PP_APP_ROOT "${_pp_root}") # pp-node's relay certificates (config/relay-certs) and its commit
set(PP_CAPABILITIES_DEFAULT "product;node;relay;mailbox;ledger")
include(PpPins)
include(PpCore) # pp-cpp-core: base, product, people, net and cmake/PpCapabilitiesRoot.cmake
include(PpNodeCapabilities)
include(PpCapabilitiesRoot)

# This repo's libraries (include/node/<folder>/, src/<folder>/): what a node hosts (capability node, folder hosting)
# and its services. Core's root builds only its own modules.
set(PP_NODE_ROOT "${_pp_root}")
# Every helper this repository defines, loaded once and unconditionally (cpp-source-layout CS007), but
# PpNodeServices: it reads which service targets exist (the default edition's set: with the ledger when
# pp_node_ledger is built) and caches it, so it loads after the services, in src/app. Loaded here, before them, it
# cached an empty set and pp-node was built without its ledger (edition=custom; #38).
include(PpNodeLibrary)
include(PpNodeNoUiDeps)
set(_pp_node_folder_node hosting)
foreach(_pp_capability node relay mailbox ledger)
  if(_pp_capability IN_LIST PP_CAPABILITIES_BUILT)
    if(_pp_capability STREQUAL "ledger" AND NOT PP_WITH_LEDGER)
      continue()
    endif()
    if(DEFINED _pp_node_folder_${_pp_capability})
      add_subdirectory(src/${_pp_node_folder_${_pp_capability}})
    else()
      add_subdirectory(src/${_pp_capability})
    endif()
  endif()
endforeach()

if(PP_NODE_BUILD_APPS)
  add_subdirectory(src/app ${CMAKE_BINARY_DIR}/src/app/node)
endif()
