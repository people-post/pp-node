include(PpNodeLibrary)
set(PP_CAPABILITY store)

# The store, a service the relay serves (projects/store ST015; node-services SV007): blobs held by accounts, its state
# in SQLite (StoreDb), each blob's bytes and leaves in files (BlobFiles), its calls on the relay protocol
# (RelayStore), its bytes on /pp/relay-store/1.0.0 (StoreEndpoint), its upkeep (StoreSweeper, StoreScrubber), the
# service that runs them while the relay role does (StoreService, StoreSettings) and `pp-node operator store`. Headless.
pp_node_add_library(pp_node_store
  SOURCES
    BlobFiles.cpp
    RelayStore.cpp
    StoreEndpoint.cpp
    StoreGate.cpp
    StoreDb.cpp
    StoreOperatorCommand.cpp
    StoreReachHint.cpp
    StoreScrubber.cpp
    StoreService.cpp
    StoreSettings.cpp
    StoreSweeper.cpp
    StoreWarningGate.cpp
  PUBLIC_LIBS
    pp_node_relay
    pp_core_blob_id
  PRIVATE_LIBS
    SQLite::SQLite3)
# Whichever node build links the service starts it (src/app/main.cpp).
target_compile_definitions(pp_node_store PUBLIC PP_NODE_HAS_STORE)

if(PP_NODE_BUILD_TESTS)
  pp_add_test_subdirectory(tests)
endif()
