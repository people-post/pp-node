include(PpNodeLibrary)
set(PP_CAPABILITY relay)

# The relay role, an add-on of pp-node-plus (projects/node-services SV007): with it on, the node is a relay. The relay
# protocol's Amp binding, its calls' router, the check of signed calls, the relay's certificate (relay_identity), and
# who is registered (registration, invites; its store in SQLite). The services it serves are capabilities of their own
# (capabilities/mailbox, …), which read their settings with ServiceSettings. Headless.
pp_node_add_library(pp_node_relay
  SOURCES
    RelayCalls.cpp
    PaymentStore.cpp
    PaymentWatcher.cpp
    RelayClaim.cpp
    RelayEndpoint.cpp
    RegistrationStore.cpp
    RelayIdentity.cpp
    RelayOffers.cpp
    RelayPayments.cpp
    RelayOperator.cpp
    RelayOperatorCommand.cpp
    RelayRegistrations.cpp
    RelaySignedCall.cpp
    RelaySqlite.cpp
    RelayService.cpp
    RelaySettings.cpp
    ServiceSettings.cpp
  PUBLIC_LIBS
    pp_mesh
    pp_core_net_cert
    pp_core_net
  PRIVATE_LIBS
    pp_core_people_card
    SQLite::SQLite3)
# Whichever node build links the service starts it (src/app/main.cpp), as PP_NODE_HAS_LEDGER does the ledger's.
target_compile_definitions(pp_node_relay PUBLIC PP_NODE_HAS_RELAY)

if(PP_NODE_BUILD_TESTS)
  pp_add_test_subdirectory(tests)
endif()
