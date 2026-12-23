include(PpCoreTesting)

add_executable(pp_node_ledger_test checked_ledger_test.cpp ledger_reader_test.cpp ledger_role_test.cpp)
target_link_libraries(pp_node_ledger_test PRIVATE
  pp_node_ledger
  pp_ledger_test_chain  # pp-ledger's in-process test chain (a test helper, PP_LEDGER_BUILD_TEST_CHAIN)
  pp_operation          # transactions the tests sign
  pp_mesh_testing
  pp_server  # AmpLedgerServer::protocolIds
  GTest::gtest
  GTest::gtest_main)
pp_core_apply_warnings(pp_node_ledger_test)
pp_core_add_gtest(pp_node_ledger_test)
