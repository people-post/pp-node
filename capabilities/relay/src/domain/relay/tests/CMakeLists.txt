include(PpBrowserTesting)

add_executable(pp_browser_domain_relay_test
  relay_calls_test.cpp
  relay_endpoint_test.cpp
  relay_identity_test.cpp
  relay_operator_test.cpp
  relay_receipts_test.cpp
  relay_registration_store_test.cpp
  relay_registrations_test.cpp
  relay_service_test.cpp
  relay_settings_test.cpp
  relay_signed_call_test.cpp
  relay_upkeep_test.cpp)
target_link_libraries(pp_browser_domain_relay_test PRIVATE
  pp_domain_relay
  pp_mesh_testing
  SQLite::SQLite3
  GTest::gtest
  GTest::gtest_main)
# pp-specs' relay_sign_vectors.json at the pinned tag (PP_SPECS_VECTORS_DIR, pp-cpp-core's cmake/PpSpecs.cmake).
target_compile_definitions(pp_browser_domain_relay_test PRIVATE
  PP_RELAY_SIGN_VECTORS_PATH="${PP_SPECS_VECTORS_DIR}/relay_sign_vectors.json")
pp_browser_apply_warnings(pp_browser_domain_relay_test)
pp_browser_add_gtest(pp_browser_domain_relay_test)
