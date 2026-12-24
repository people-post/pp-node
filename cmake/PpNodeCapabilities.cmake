# pp-node's capabilities above pp-cpp-core's five: what each builds on, their order, and what the build adds for them.
# Included before pp-cpp-core's cmake/PpCapabilitiesRoot.cmake, which builds them (this repo's root); an app that pins
# this repo adds the same folders itself.
include_guard(GLOBAL)
# What a node hosts for the mesh (src/hosting, pp_node_hosting): pp-node's since pp-cpp-core v3.0.0 dropped its node
# capability. It takes the host's mesh settings (core::MeshConfig), product's since pp-cpp-core v7.25.0 (pp-specs DG008).
set(PP_CAPABILITY_BELOW_node base product people payment net)
# The relay role, an add-on only pp-node-plus links (node-services SV007), and the services it serves.
set(PP_CAPABILITY_BELOW_relay base people payment net)
set(PP_CAPABILITY_BELOW_mailbox base people payment net relay)
set(PP_CAPABILITY_BELOW_store base people payment net relay)
# pp-node's ledger role: a pp-ledger relay or miner on the node's mesh.
set(PP_CAPABILITY_BELOW_ledger base)
set(PP_CAPABILITY_ORDER_EXTRA node relay mailbox store ledger)
get_filename_component(PP_CAPABILITIES_DIR "${CMAKE_CURRENT_LIST_DIR}/../capabilities" ABSOLUTE)
set(PP_CAPABILITIES_APP_MODULES PpNodeCapabilitiesBuild)
