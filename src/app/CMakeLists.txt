# pp-node, the headless node: its two builds (pp-node, pp-node-plus), its tests and its lab tools. This repo's root adds
# this folder (CMakeLists.txt), and the configure of an app that pins this repo adds it from the pin; both put its
# binaries under build/src/app/node.
if(PP_IS_MOBILE)
  return()
endif()

include(PpCoreWarnings)
include(PpNodeNoUiDeps)
# The home page's claim code as a QR (pp-cpp-third-party's qrcodegen).
include(PpThirdParty)
pp_node_third_party(qrcodegen)

# The node app's sources but main: both editions link them (projects/node-relay NR001).
add_library(pp_app_node STATIC
NodeBootstrap.cpp
NodeChild.cpp
NodeConfigLoad.cpp
NodeEnvOverlay.cpp
NodeServiceAsks.cpp
NodeHeartbeat.cpp
NodeHomePage.cpp
NodeKeptPin.cpp
NodeOwnerStatus.cpp
NodeMeshPublish.cpp
NodeOutward.cpp
NodeDhtHelpConfig.cpp
NodeParties.cpp
NodeReach.cpp
NodeReset.cpp
NodeMetrics.cpp
NodeStatus.cpp
NodeUpgradeNotice.cpp
)
# "app/…" from src/, "node/<service>/…" from include/. Not the repo root, so this target cannot see another app's sources.
target_include_directories(pp_app_node PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}/..
  ${PP_NODE_ROOT}/include
)
target_link_libraries(pp_app_node PUBLIC
  pp_core_net_registration
  pp_node_hosting
  pp_mesh
  pp_core_people
  pp_core_net
  pp_core_crypto
  pp_core_product_data
  pp_core_platform
  pp_core_product
  pp_core_product_status
  pp_core_runtime
  pp_core_error
  pp_core_base
  pp_core_sockets
  Threads::Threads
  sodium
  CURL::libcurl
PRIVATE
  qrcodegen
)
pp_core_apply_warnings(pp_app_node)
# The third-party notices of this build (cmake/PpNodeNotices.cmake; CS023): ThirdPartyNotices() and the
# THIRD_PARTY_NOTICES.md beside the binaries, which every package carries.
pp_node_third_party_notices(pp_app_node)

# The two node binaries, each with its set of services (cmake/PpNodeServices.cmake; projects/node-relay NR001):
# pp-node, what everyone who helps the mesh runs (the ledger role), and pp-node-plus, with the add-ons (the relay).
# -DPP_NODE_SERVICES=… / -DPP_NODE_PLUS_SERVICES=… build either with another set. A desktop tree builds pp-node-plus only
# when asked (--target pp-node-plus); the headless build (the package script, CI's node-editions job) builds both.
include(PpNodeServices)
pp_add_node_binary(pp-node "${PP_NODE_SERVICES}")
if(PP_HEADLESS)
  pp_add_node_binary(pp-node-plus "${PP_NODE_PLUS_SERVICES}")
else()
  pp_add_node_binary(pp-node-plus "${PP_NODE_PLUS_SERVICES}" EXCLUDE_FROM_ALL)
endif()

install(TARGETS pp-node RUNTIME DESTINATION bin)
install(FILES ${CMAKE_CURRENT_BINARY_DIR}/THIRD_PARTY_NOTICES.md DESTINATION share/doc/pp-node)

# Lab / smoke tools (not shipped in the node image): the Amp probe and the stress lab's load generator. The app's
# probes (pp-app-probe, pp-call-probe) are the app's, in src/app/probes.
add_subdirectory(tools)

if(PP_NODE_BUILD_TESTS)
  add_executable(pp_node_test
tests/node_status_test.cpp
tests/node_config_test.cpp
tests/node_env_overlay_test.cpp
tests/node_service_asks_test.cpp
tests/node_heartbeat_test.cpp
tests/node_upgrade_notice_test.cpp
tests/node_home_page_test.cpp
tests/node_kept_pin_test.cpp
tests/node_profile_close_test.cpp
tests/node_owner_status_test.cpp
tests/node_mesh_publish_test.cpp
tests/node_outward_test.cpp
tests/node_dht_help_config_test.cpp
tests/node_parties_test.cpp
tests/node_reach_test.cpp
tests/node_reset_test.cpp
tests/node_child_test.cpp
tests/node_third_party_notices_test.cpp
${CMAKE_CURRENT_BINARY_DIR}/NodeThirdPartyNotices.cpp
NodeHeartbeat.cpp
NodeHomePage.cpp
NodeKeptPin.cpp
NodeOwnerStatus.cpp
NodeMeshPublish.cpp
NodeOutward.cpp
NodeDhtHelpConfig.cpp
NodeParties.cpp
NodeReach.cpp
NodeReset.cpp
NodeUpgradeNotice.cpp
NodeMetrics.cpp
NodeStatus.cpp
NodeConfigLoad.cpp
NodeEnvOverlay.cpp
NodeServiceAsks.cpp
NodeBootstrap.cpp
NodeChild.cpp
  )
  target_include_directories(pp_node_test PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/..
    ${PP_NODE_ROOT}/include
  )
  target_link_libraries(pp_node_test PRIVATE
    GTest::gtest
    GTest::gtest_main
    pp_node_hosting
    pp_core_product_data
    pp_core_base
    pp_core_tls
    pp_core_net
    pp_core_net_registration
    pp_mesh_host
    pp_core_product_status
    pp_core_sockets
    qrcodegen
    Threads::Threads
  )
  target_compile_definitions(pp_node_test PRIVATE
    PP_NODE_NOTICES_FILE="${CMAKE_CURRENT_BINARY_DIR}/THIRD_PARTY_NOTICES.md")
  pp_core_apply_warnings(pp_node_test)
  include(PpCoreTesting)
  pp_core_add_gtest(pp_node_test)
  # The flag prints the notices: pp-node's own, then its pins'.
  add_test(NAME pp_node_third_party_notices_flag COMMAND pp-node --third-party-notices)
  set_tests_properties(pp_node_third_party_notices_flag PROPERTIES
    PASS_REGULAR_EXPRESSION "# Third-party notices: pp-node\n.*# Third-party notices: pp-cpp-crypto\n")
  # The node as a parent process's child (docs/CHILD.md), run whole: its lines, its stop with its input, a refusal.
  find_package(Python3 COMPONENTS Interpreter)
  if(TARGET pp-node-plus AND Python3_Interpreter_FOUND AND NOT WIN32)
    add_test(NAME pp_node_child_smoke
      COMMAND ${Python3_EXECUTABLE} ${PP_NODE_ROOT}/scripts/test/pp_node_child_smoke.py $<TARGET_FILE:pp-node-plus>)
    set_tests_properties(pp_node_child_smoke PROPERTIES TIMEOUT 300)
  endif()

  # The relay's payment ledgers (NodePaymentLedgers.h) and its operator command: where the relay and the ledger
  # capability are both built, on pp-ledger's in-process test chain.
  if(TARGET pp_node_relay AND TARGET pp_node_ledger AND TARGET pp_ledger_test_chain)
    add_executable(pp_node_payment_ledgers_test tests/node_payment_ledgers_test.cpp)
    target_include_directories(pp_node_payment_ledgers_test PRIVATE
      ${CMAKE_CURRENT_SOURCE_DIR}/..
      ${PP_NODE_ROOT}/include)
    target_link_libraries(pp_node_payment_ledgers_test PRIVATE
      pp_node_relay
      pp_node_ledger
      pp_ledger_test_chain
      pp_mesh
      pp_core_people
      pp_core_base
      GTest::gtest
      GTest::gtest_main)
    pp_core_apply_warnings(pp_node_payment_ledgers_test)
    pp_core_add_gtest(pp_node_payment_ledgers_test)
  endif()

  # The presets (docs/PRESETS.md): each file against the node's loader and its services' readers, where the relay, the
  # mailbox and the store are built (the presets turn them on).
  if(TARGET pp_node_relay AND TARGET pp_node_mailbox AND TARGET pp_node_store)
    add_executable(pp_node_presets_test
tests/node_presets_test.cpp
NodeConfigLoad.cpp
NodeOutward.cpp
NodeDhtHelpConfig.cpp
NodeEnvOverlay.cpp)
    target_include_directories(pp_node_presets_test PRIVATE
      ${CMAKE_CURRENT_SOURCE_DIR}/..
      ${PP_NODE_ROOT}/include)
    target_link_libraries(pp_node_presets_test PRIVATE
      GTest::gtest
      GTest::gtest_main
      pp_node_relay
      pp_node_mailbox
      pp_node_store
      pp_node_hosting
      pp_core_product_data
      pp_core_base
      pp_mesh_host)
    target_compile_definitions(pp_node_presets_test PRIVATE
      PP_NODE_PRESETS_DIR="${PP_NODE_ROOT}/packaging/pp-node/presets")
    pp_core_apply_warnings(pp_node_presets_test)
    pp_core_add_gtest(pp_node_presets_test)
  endif()

  # The node's loader against the app's (node_config_app_test): only where the app's config is built.
  if(TARGET pp_foundation_data)
    add_executable(pp_node_config_app_test
tests/node_config_app_test.cpp
NodeConfigLoad.cpp)
    target_include_directories(pp_node_config_app_test PRIVATE
      ${CMAKE_CURRENT_SOURCE_DIR}/..
      ${PP_NODE_ROOT}/include)
    target_link_libraries(pp_node_config_app_test PRIVATE
      GTest::gtest
      GTest::gtest_main
      pp_foundation_data
      pp_core_base)
    pp_core_apply_warnings(pp_node_config_app_test)
    pp_core_add_gtest(pp_node_config_app_test)
  endif()
endif()
