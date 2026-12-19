# A minimal project outside pp that asks pp-node for what a node hosts alone (PP_NODE_CAPABILITIES=node; pp-specs
# mesh-node-boundary MB008), the way an app that links pp::node_hosting adds it (docs/BUILD.md § Adding pp-node to
# another project). CI's consumer job configures and builds it; it fails here when pp-node builds more than was asked
# for (the relay, the mailbox, the store, the ledger role or their SQLite and pp-ledger) or hosting does not link on its own.
#
#   cmake -S cmake/consumers/hosting -B build-consumer-hosting -G Ninja [-DPP_NODE_DIR=<checkout>]
#   cmake --build build-consumer-hosting

cmake_minimum_required(VERSION 3.24)
project(pp_node_consumer_hosting LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

get_filename_component(_default_dir "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
set(PP_NODE_DIR "${_default_dir}" CACHE PATH "The pp-node checkout to add")
set(PP_NODE_CAPABILITIES node)
add_subdirectory("${PP_NODE_DIR}" pp-node)

if(NOT TARGET pp::node_hosting)
  message(FATAL_ERROR "pp-node did not define pp::node_hosting")
endif()
foreach(_target pp::node_relay pp::node_mailbox pp::node_store pp::node_ledger pp_node_relay pp_node_mailbox
                pp_node_store pp_node_ledger SQLite::SQLite3 pp_server)
  if(TARGET ${_target})
    message(FATAL_ERROR "pp-node defined ${_target}, which PP_NODE_CAPABILITIES=node does not ask for")
  endif()
endforeach()
if(DEFINED CACHE{PP_CAPABILITIES})
  message(FATAL_ERROR "pp-node left PP_CAPABILITIES in this project's cache")
endif()

add_executable(pp_node_consumer_hosting main.cpp)
target_link_libraries(pp_node_consumer_hosting PRIVATE pp::node_hosting)
