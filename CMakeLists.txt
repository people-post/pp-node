# pp-node (people-post, pp-browser projects/capability-repos CR027, CR028): the headless mesh node — its two builds
# (pp-node, pp-node-plus; projects/node-relay NR001), its add-on and ledger services (capabilities/relay,
# capabilities/mailbox, capabilities/ledger), its packaging, tests and lab tools. The capabilities it builds on (base, product, people, net,
# node) are pp-cpp-core's, at the pin (cmake/PpPins.cmake). Linux and macOS:
#
#   cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
#   cmake --build build --target pp-node pp-node-plus
#   ctest --test-dir build
#
# On Windows the capabilities and their tests only (-DPP_NODE_BUILD_APPS=OFF), as pp-dude builds them there.
#
# The binaries are under build/src/app/node, where pp-browser's build puts them too (the scripts and labs find them
# there). pp-browser pins this repo and adds its folders to its own configure.
cmake_minimum_required(VERSION 3.24)

get_filename_component(_pp_root "${CMAKE_CURRENT_SOURCE_DIR}" ABSOLUTE)
list(APPEND CMAKE_MODULE_PATH "${_pp_root}/cmake")
include(CompilerCache)
pp_node_configure_compiler_cache()

# A release passes both from its tag (release.yml); a development build is this line's.
set(PP_BROWSER_VERSION "10.2.0" CACHE STRING "Numeric pp-node version for CMake project()")
set(PP_BROWSER_RELEASE_VERSION "" CACHE STRING "Full release version (e.g. 10.1.0-rc.1); empty: PP_BROWSER_VERSION")

project(pp-node VERSION ${PP_BROWSER_VERSION} LANGUAGES CXX C)
option(PP_NODE_BUILD_APPS "The pp-node binaries; OFF: the capabilities and their tests only" ON)
if(CMAKE_SYSTEM_NAME MATCHES "iOS|Android" OR (WIN32 AND PP_NODE_BUILD_APPS))
  message(FATAL_ERROR "pp-node builds on Linux and macOS (on Windows its capabilities only: -DPP_NODE_BUILD_APPS=OFF)")
endif()

set(PP_BROWSER_HEADLESS ON CACHE BOOL "Headless: pp-node draws nothing" FORCE)
set(PP_APP_ROOT "${_pp_root}") # pp-node's relay certificates (config/relay-certs) and its commit
set(PP_CAPABILITIES_DEFAULT "product;node;relay;mailbox;ledger")
include(PpPins)
include(PpCore) # pp-cpp-core: base, product, people, net, node and cmake/PpCapabilitiesRoot.cmake
include(PpNodeCapabilities)
include(PpCapabilitiesRoot)

# This repo's services (include/node/<service>/, src/<service>/). Core's root builds only its own modules.
set(PP_NODE_ROOT "${_pp_root}")
# Every helper this repository defines, loaded once and unconditionally (cpp-source-layout CS007), but
# PpNodeServices: it reads which service targets exist (the default edition's set: with the ledger when
# pp_node_ledger is built) and caches it, so it loads after the services, in src/app. Loaded here, before them, it
# cached an empty set and pp-node was built without its ledger (edition=custom; #38).
include(PpNodeLibrary)
include(PpNodeNoUiDeps)
foreach(_pp_service relay mailbox ledger)
  if(_pp_service IN_LIST PP_CAPABILITIES_BUILT)
    if(_pp_service STREQUAL "ledger" AND NOT PP_BROWSER_WITH_LEDGER)
      continue()
    endif()
    add_subdirectory(src/${_pp_service})
  endif()
endforeach()

if(PP_NODE_BUILD_APPS)
  add_subdirectory(src/app ${CMAKE_BINARY_DIR}/src/app/node)
endif()
