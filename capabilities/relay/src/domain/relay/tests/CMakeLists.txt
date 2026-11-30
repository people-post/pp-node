include(PpBrowserTesting)

add_executable(pp_browser_domain_relay_test
  relay_calls_test.cpp
  relay_endpoint_test.cpp
  relay_identity_test.cpp
  relay_operator_test.cpp
  relay_service_test.cpp
  relay_settings_test.cpp)
target_link_libraries(pp_browser_domain_relay_test PRIVATE
  pp_domain_relay
  pp_mesh_testing
  GTest::gtest
  GTest::gtest_main)
pp_browser_apply_warnings(pp_browser_domain_relay_test)
pp_browser_add_gtest(pp_browser_domain_relay_test)
