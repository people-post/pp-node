# The node's lab / smoke tools (not shipped in the node image). Their binaries land in the pp-node build dir (scripts and
# the hard lab mount it as /probes). The app's probes (pp-app-probe, pp-call-probe) are in src/app/probes.
include(PpCoreWarnings)
# Beside the node binaries: src/app's binary folder (build/src/app/node at the top level).
get_filename_component(_pp_node_tools_out "${CMAKE_CURRENT_BINARY_DIR}/.." ABSOLUTE)

# Amp thin-client probes — ephemeral AmpStack, no Libp2pHost.
set(_pp_probe_libs
  pp_mesh
  pp_amp_link
  pp_core_crypto
  pp_amp_l1
  pp_core_base
  Threads::Threads
  sodium
)

# What the probe and the lab client share (projects/node-lab NL006): an Amp stack on a socket, pumping, waiting on a
# mesh client's completion.
add_library(pp_node_tools_common STATIC common/AmpPeer.cpp)
target_include_directories(pp_node_tools_common PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)
target_link_libraries(pp_node_tools_common PUBLIC ${_pp_probe_libs})
pp_core_apply_warnings(pp_node_tools_common)

add_executable(pp-node-probe probe/main.cpp)
target_link_libraries(pp-node-probe PRIVATE pp_node_tools_common ${_pp_probe_libs})
pp_core_apply_warnings(pp-node-probe)
set_target_properties(pp-node-probe PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${_pp_node_tools_out}")
install(TARGETS pp-node-probe RUNTIME DESTINATION bin)

# Stress lab load generator: many Amp clients against one pp-node.
add_executable(pp-node-load load/main.cpp)
target_link_libraries(pp-node-load PRIVATE ${_pp_probe_libs})
pp_core_apply_warnings(pp-node-load)
set_target_properties(pp-node-load PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${_pp_node_tools_out}")

# The node lab's device (tools/lab/README.md; projects/node-lab NL002, NL006): a long-lived JSON-lines client the lab
# drives in network namespaces. Built with PP_NODE_BUILD_LAB, as the libraries' labs build their nodes.
if(PP_NODE_BUILD_LAB)
  add_executable(pp-node-lab-client lab-client/main.cpp lab-client/LabClient.cpp lab-client/LabStore.cpp)
  target_link_libraries(pp-node-lab-client PRIVATE
    pp_node_tools_common
    pp_core_people
    pp_core_people_card
    pp_core_net_cert
    pp_core_net
    pp_core_blob_id
    ${_pp_probe_libs})
  pp_core_apply_warnings(pp-node-lab-client)
  set_target_properties(pp-node-lab-client PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${_pp_node_tools_out}")
endif()
