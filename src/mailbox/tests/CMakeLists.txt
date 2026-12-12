include(PpCoreTesting)

add_executable(pp_node_mailbox_test
  mailbox_calls_test.cpp
  mailbox_service_test.cpp
  mailbox_settings_test.cpp
  mailbox_store_test.cpp)
target_link_libraries(pp_node_mailbox_test PRIVATE
  pp_node_mailbox
  pp_mesh_testing
  SQLite::SQLite3
  GTest::gtest
  GTest::gtest_main)
pp_core_apply_warnings(pp_node_mailbox_test)
pp_core_add_gtest(pp_node_mailbox_test)
