include(PpCoreTesting)

add_executable(pp_node_relay_test
  relay_calls_test.cpp
  relay_claim_test.cpp
  relay_endpoint_test.cpp
  relay_identity_test.cpp
  relay_offers_test.cpp
  relay_payment_watcher_test.cpp
  relay_payments_test.cpp
  relay_operator_test.cpp
  relay_receipts_test.cpp
  relay_registration_store_test.cpp
  relay_registrations_test.cpp
  relay_service_test.cpp
  relay_settings_test.cpp
  relay_signed_call_test.cpp
  relay_upkeep_test.cpp)
target_link_libraries(pp_node_relay_test PRIVATE
  pp_node_relay
  pp_mesh_testing
  SQLite::SQLite3
  GTest::gtest
  GTest::gtest_main)
# The relay's private headers (src/relay/), as the library includes them.
target_include_directories(pp_node_relay_test PRIVATE "${PP_NODE_ROOT}/src")
# pp-specs' relay_sign_vectors.json and node_relay_vectors.json at the pinned tag (PP_SPECS_VECTORS_DIR, pp-cpp-core's
# cmake/PpSpecs.cmake).
target_compile_definitions(pp_node_relay_test PRIVATE
  PP_RELAY_SIGN_VECTORS_PATH="${PP_SPECS_VECTORS_DIR}/relay_sign_vectors.json"
  PP_NODE_RELAY_VECTORS_PATH="${PP_SPECS_VECTORS_DIR}/node_relay_vectors.json")
pp_core_apply_warnings(pp_node_relay_test)
pp_core_add_gtest(pp_node_relay_test)
