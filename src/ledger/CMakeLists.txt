include(PpNodeLibrary)
set(PP_CAPABILITY ledger)

# pp-node's ledger role (pp-ledger platform-integration pi4): one pp-ledger relay or miner on the node's mesh runtime.
# Only node builds link it, and pp-ledger privately, so its include tree stays out of every other target. Whichever
# node build links it starts it (src/app/main.cpp, PP_NODE_HAS_LEDGER).
pp_node_add_library(pp_node_ledger
  SOURCES
    CheckedLedger.cpp
    LedgerReader.cpp
    LedgerRole.cpp
  PUBLIC_LIBS
    pp_mesh)
target_link_libraries(pp_node_ledger PRIVATE pp_server)
target_compile_definitions(pp_node_ledger PUBLIC PP_NODE_HAS_LEDGER)

if(PP_NODE_BUILD_TESTS)
  pp_add_test_subdirectory(tests)
endif()
