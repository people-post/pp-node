include(PpCoreTesting)

add_executable(pp_node_store_test
  blob_files_test.cpp
  blob_id_vectors_test.cpp
  relay_store_test.cpp
  store_endpoint_test.cpp
  store_scrubber_test.cpp
  store_db_test.cpp
  store_operator_command_test.cpp
  store_reach_hint_test.cpp
  store_settings_test.cpp
  store_sweeper_test.cpp
  store_warning_gate_test.cpp)
target_link_libraries(pp_node_store_test PRIVATE
  pp_node_store
  pp_mesh_testing
  SQLite::SQLite3
  GTest::gtest
  GTest::gtest_main)
# pp-specs' node_relay_vectors.json at the pinned tag (PP_SPECS_VECTORS_DIR, pp-cpp-core's cmake/PpSpecs.cmake).
target_compile_definitions(pp_node_store_test PRIVATE
  PP_STORE_VECTORS_PATH="${PP_SPECS_VECTORS_DIR}/node_relay_vectors.json")
pp_core_apply_warnings(pp_node_store_test)
pp_core_add_gtest(pp_node_store_test)
