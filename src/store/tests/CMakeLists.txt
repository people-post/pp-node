include(PpCoreTesting)

add_executable(pp_node_store_test
  blob_files_test.cpp
  store_db_test.cpp
  store_sweeper_test.cpp)
target_link_libraries(pp_node_store_test PRIVATE
  pp_node_store
  SQLite::SQLite3
  GTest::gtest
  GTest::gtest_main)
pp_core_apply_warnings(pp_node_store_test)
pp_core_add_gtest(pp_node_store_test)
