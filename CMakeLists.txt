# pp-node (people-post): the headless mesh node — its two builds
# (pp-node, pp-node-plus; projects/node-relay NR001), its add-on and ledger services (capabilities/relay,
# capabilities/mailbox, capabilities/store, capabilities/ledger), what a node hosts for the mesh (node: src/hosting), its
# packaging, tests and lab tools. The capabilities it builds on (base, product, people, net) are pp-cpp-core's, at the pin
# (cmake/PpPins.cmake); the mesh and Amp are added here (cmake/PpCppMesh.cmake, cmake/PpCppAmp.cmake). Linux and macOS:
#
#   cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
#   cmake --build build --target pp-node pp-node-plus
#   ctest --test-dir build
#
# On Windows the capabilities and their tests only (-DPP_NODE_BUILD_APPS=OFF), as an app builds them there.
#
# The binaries are under build/src/app/node, where the build of an app that pins this repo puts them too (the scripts
# and labs find them there): such an app adds this repo's folders to its own configure. Another project may also add
# this root for the libraries alone (docs/BUILD.md § Adding pp-node to another project; cmake/consumers/library).
cmake_minimum_required(VERSION 3.24)

get_filename_component(_pp_root "${CMAKE_CURRENT_SOURCE_DIR}" ABSOLUTE)
# Ahead of a consumer's own modules: a project that adds pp-node may have modules of the same names (PpCore, PpPins).
list(PREPEND CMAKE_MODULE_PATH "${_pp_root}/cmake")
include(CompilerCache)
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR) # the top-level project (PROJECT_IS_TOP_LEVEL, before project())
  # The compiler cache is the top-level project's (pp-specs cpp-source-layout CS013): a project that adds pp-node keeps
  # its own.
  pp_configure_compiler_cache()
  # The old names of pp-node's own settings (CS011 as amended, CS018), read for one release (10.2) and then ignored:
  # one given (on the command line or left in the cache) is copied to its new name, with a deprecation message, and
  # dropped from the cache. Only at the top level: inside another project PP_VERSION and the rest are that project's.
  foreach(_pp_rename PP_VERSION:PP_NODE_VERSION PP_RELEASE_VERSION:PP_NODE_RELEASE_VERSION
                     PP_BUILD_TESTS:PP_NODE_BUILD_TESTS PP_CAPABILITIES:PP_NODE_CAPABILITIES)
    string(REPLACE ":" ";" _pp_rename "${_pp_rename}")
    list(GET _pp_rename 0 _pp_old)
    list(GET _pp_rename 1 _pp_new)
    if(DEFINED CACHE{${_pp_old}})
      message(DEPRECATION "pp-node: ${_pp_old} is now ${_pp_new} (pp-specs cpp-source-layout CS018); "
                          "${_pp_old}=${${_pp_old}} is read as ${_pp_new} in 10.2 only. Pass -D${_pp_new} instead.")
      get_property(_pp_type CACHE ${_pp_old} PROPERTY TYPE)
      if(_pp_type STREQUAL "UNINITIALIZED")
        set(_pp_type STRING)
      endif()
      set(${_pp_new} "${${_pp_old}}" CACHE ${_pp_type} "" FORCE)
      unset(${_pp_old} CACHE)
    endif()
  endforeach()
endif()

# pp-node's own version (CS018). A release passes both from its tag (release.yml); a development build is this line's.
set(PP_NODE_VERSION "11.5.0" CACHE STRING "Numeric pp-node version for CMake project()")
set(PP_NODE_RELEASE_VERSION "" CACHE STRING "Full release version (e.g. 10.1.0-rc.1); empty: PP_NODE_VERSION")

project(pp-node VERSION ${PP_NODE_VERSION} LANGUAGES CXX C)
# pp-node's own default build type (Release, on a single-config generator, when none is given), set here rather than
# relying on pp-cpp-core's root to force it (CS018). Only at the top level: a project that adds pp-node keeps its own.
if(PROJECT_IS_TOP_LEVEL AND NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()
# A Release build on Linux keeps only the code its binaries reach (the small default binary, projects/node-relay NR001):
# every function and object in a section of its own, and the linker drops each section nothing refers to. Set before
# the pins are added, so the libraries' code is in sections too, and for every Linux Release build of this project: the
# package build, the labs and CI's Release builds and tests link the same way. A Debug build, macOS (no node release
# is built there) and a project that adds pp-node keep their own.
if(PROJECT_IS_TOP_LEVEL AND CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  add_compile_options("$<$<CONFIG:Release>:-ffunction-sections;-fdata-sections>")
  add_link_options("$<$<CONFIG:Release>:LINKER:--gc-sections>")
endif()
# What only this repository's own build needs is on at the top level and off when another project adds pp-node
# (CS013, CS014): the binaries (which go to a fixed place in the build folder, build/src/app/node, where the scripts and
# labs look), the tests and the lab's client. Such a project adds pp-node for its libraries (PP_NODE_CAPABILITIES).
option(PP_NODE_BUILD_APPS "The pp-node binaries; OFF: the capabilities (and their tests) only" ${PROJECT_IS_TOP_LEVEL})
option(PP_NODE_BUILD_TESTS "pp-node's tests (with pp-cpp-core's capabilities' own, at core's pin)" ${PROJECT_IS_TOP_LEVEL})
option(PP_NODE_BUILD_LAB "The node lab's client, pp-node-lab-client (tools/lab/README.md)" ${PROJECT_IS_TOP_LEVEL})
if(CMAKE_SYSTEM_NAME MATCHES "iOS|Android" OR (WIN32 AND PP_NODE_BUILD_APPS))
  message(FATAL_ERROR "pp-node builds on Linux and macOS (on Windows its capabilities only: -DPP_NODE_BUILD_APPS=OFF)")
endif()

# Headless: pp-node draws nothing. PP_HEADLESS is the whole build's setting (CS018): a default here, checked, not forced,
# where the binaries need it. Inside another project that did not choose, the default is a plain variable in this
# directory: pp-node's capabilities build headless, and the consumer's cache is left alone.
if(PROJECT_IS_TOP_LEVEL)
  set(PP_HEADLESS ON CACHE BOOL "Headless: pp-node draws nothing")
elseif(NOT DEFINED PP_HEADLESS)
  set(PP_HEADLESS ON)
endif()
if(PP_NODE_BUILD_APPS AND DEFINED PP_HEADLESS AND NOT PP_HEADLESS)
  message(FATAL_ERROR "pp-node's binaries are headless: PP_HEADLESS=OFF builds only its capabilities "
                      "(-DPP_NODE_BUILD_APPS=OFF)")
endif()
# pp-cpp-core reads the shared names (its cmake/PpCapabilitiesRoot.cmake, at core's pin): the app's version, which its
# product capability names, and whether its capabilities' tests and test helpers come in. Plain variables in this
# directory: as the top-level project pp-node is the app; inside another project, a version that project set stays.
if(PROJECT_IS_TOP_LEVEL OR NOT DEFINED PP_VERSION)
  set(PP_VERSION "${PP_NODE_VERSION}")
  set(PP_RELEASE_VERSION "${PP_NODE_RELEASE_VERSION}")
endif()
# pp-node's tests use pp-cpp-core's testing setup (googletest, the pp-specs vectors, its testing/ kits); core's own
# tests run in core's CI, not here: each repository runs its own tests.
set(PP_CORE_TESTING ${PP_NODE_BUILD_TESTS})
set(PP_CORE_BUILD_TESTS OFF)
set(PP_APP_ROOT "${_pp_root}") # pp-node's relay certificates (config/relay-certs) and its commit
# Which of pp-node's capabilities to build, each with what is below it (pp-specs mesh-node-boundary MB008): pp-node's
# own selector, since PP_CAPABILITIES is the whole build's (CS018). A project that adds pp-node asks for what it links,
# e.g. node (pp::node_hosting) alone. pp-cpp-core's root reads PP_CAPABILITIES: here a variable of pp-node's directory
# only, and the cache entry core's root makes for it is dropped again unless it was there before (a consumer's own).
set(PP_NODE_CAPABILITIES "product;node;relay;mailbox;store;ledger" CACHE STRING
    "pp-node's capabilities to build, each with what is below it (;-list: product node relay mailbox store ledger)")
if(PP_NODE_BUILD_APPS)
  foreach(_pp_capability product node relay mailbox)
    if(NOT _pp_capability IN_LIST PP_NODE_CAPABILITIES)
      message(FATAL_ERROR "pp-node's binaries need product, node, relay and mailbox "
                          "(PP_NODE_CAPABILITIES=${PP_NODE_CAPABILITIES}); fewer build its libraries alone "
                          "(-DPP_NODE_BUILD_APPS=OFF)")
    endif()
  endforeach()
endif()
set(PP_CAPABILITIES_DEFAULT "${PP_NODE_CAPABILITIES}")
set(PP_CAPABILITIES "${PP_NODE_CAPABILITIES}")
if(DEFINED CACHE{PP_CAPABILITIES})
  set(_pp_node_keep_shared_capabilities TRUE)
endif()
include("${_pp_root}/cmake/PpPins.cmake") # by path: a consumer's own PpPins is not this one
include(PpCore) # pp-cpp-core: base, product, people, net and cmake/PpCapabilitiesRoot.cmake
include(PpNodeCapabilities)
# googletest (with the tests only) before pp-cpp-core's root, which then adds none of its own (CS014, CS020).
include(PpThirdParty)
if(PP_NODE_BUILD_TESTS)
  pp_node_third_party(googletest)
endif()
include(PpCapabilitiesRoot)
if(NOT _pp_node_keep_shared_capabilities)
  unset(PP_CAPABILITIES CACHE)
endif()

# This repo's libraries (include/node/<folder>/, src/<folder>/): what a node hosts (capability node, folder hosting)
# and its services. Core's root builds only its own modules.
set(PP_NODE_ROOT "${_pp_root}")
# Every helper this repository defines, loaded once and unconditionally (cpp-source-layout CS007), but
# PpNodeServices: it reads which service targets exist (the default edition's set: with the ledger when
# pp_node_ledger is built) and caches it, so it loads after the services, in src/app. Loaded here, before them, it
# cached an empty set and pp-node was built without its ledger (edition=custom; #38).
include(PpNodeLibrary)
include(PpNodeNoUiDeps)
include(PpNodeNotices)
set(_pp_node_folder_node hosting)
foreach(_pp_capability node relay mailbox store ledger)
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
  add_subdirectory(src/app ${CMAKE_CURRENT_BINARY_DIR}/src/app/node)
endif()
