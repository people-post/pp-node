include(PpCoreTesting)

add_executable(pp_node_hosting_test node_mesh_services_test.cpp)
target_link_libraries(pp_node_hosting_test PRIVATE
  pp_node_hosting
  pp_mesh_testing
  GTest::gtest
  GTest::gtest_main)
pp_core_apply_warnings(pp_node_hosting_test)
pp_core_add_gtest(pp_node_hosting_test)
