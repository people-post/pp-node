# Add people-post/pp-ledger for pp-node's ledger role (pp-ledger projects/platform-integration pi4):
# one relay or miner per node, on the node's mesh runtime. Target: pp_server (pp::server, with
# RoleRunner); only pp_node_ledger (capabilities/ledger) links it, privately.
#
# At its pin (cmake/PpPins.cmake; PP_LEDGER_GIT_TAG: a library tag `lib-vX.Y.Z`, pp-ledger RL013), a local checkout
# (PP_LEDGER_SOURCE_DIR) or a sibling (PP_SIBLINGS_DIR). Include after pp-cpp-common, pp-cpp-crypto and pp-cpp-amp
# (cmake/PpCppAmp.cmake): pp-ledger takes those targets from here, and its own pin list (since lib-v2.2.0) gives way to
# ours. Off on mobile (no pp-node there).

if(PP_IS_MOBILE)
  set(_pp_ledger_default OFF)
else()
  set(_pp_ledger_default ON)
endif()
option(PP_WITH_LEDGER "pp-node can run a pp-ledger relay or miner (--ledger-role)" ${_pp_ledger_default})
if(NOT PP_WITH_LEDGER OR TARGET pp_server)
  return()
endif()

# pp-ledger's own apps, HTTP server and tests build in its repo: each is off when another project adds it (its defaults;
# pp-specs cpp-source-layout CS014). Its -Werror follows the build's PP_WARNINGS_AS_ERRORS (since lib-v2.2.0).

# Its in-process test chain (pp::ledger_test_chain) is a test helper: on with this repository's tests, for the checked
# ledger reads (projects/relay-payment RP012). Its tests stay off.
if(PP_NODE_BUILD_TESTS)
  set(PP_LEDGER_BUILD_TEST_CHAIN ON CACHE BOOL "Build the in-process test chain (pp::ledger_test_chain)")
endif()

pp_pin_make_available(pp-ledger)

if(NOT TARGET pp_server)
  message(FATAL_ERROR "pp-ledger did not define target pp_server")
endif()
