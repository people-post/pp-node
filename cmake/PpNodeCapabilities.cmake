# pp-node's capabilities above pp-cpp-core's five (projects/capability-repos CR027): what each builds on, their order,
# and what the build adds for them. Included before pp-cpp-core's cmake/PpCapabilitiesRoot.cmake, which builds them
# (this repo's root); pp-browser, which pins this repo, adds the same folders itself.
include_guard(GLOBAL)
# The message relay, an add-on only pp-node-plus links (node-relay NR001).
set(PP_CAPABILITY_BELOW_relay base people net)
# pp-node's ledger role: a pp-ledger relay or miner on the node's mesh.
set(PP_CAPABILITY_BELOW_ledger base)
set(PP_CAPABILITY_ORDER_EXTRA relay ledger)
get_filename_component(PP_CAPABILITIES_DIR "${CMAKE_CURRENT_LIST_DIR}/../capabilities" ABSOLUTE)
set(PP_CAPABILITIES_APP_MODULES PpNodeCapabilitiesBuild)
